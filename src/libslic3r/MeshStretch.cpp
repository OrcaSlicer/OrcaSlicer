#include "MeshStretch.hpp"

#include "Point.hpp"
#include "TriangleMesh.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Slic3r {

indexed_triangle_set its_stretch(const indexed_triangle_set &mesh, const Vec3d &normal, double offset, const Vec3d &shift)
{
    assert(normal.dot(shift) > 0.);
    constexpr double on_plane = 1e-4;

    indexed_triangle_set out;
    out.vertices = mesh.vertices;

    std::vector<double> distance;
    distance.reserve(mesh.vertices.size());
    for (const stl_vertex &v : mesh.vertices) {
        const double d = normal.dot(v.cast<double>()) - offset;
        distance.push_back(std::abs(d) < on_plane ? 0. : d);
    }

    // The intersection is computed once per edge, so both neighbouring triangles share it.
    std::unordered_map<size_t, int> cut_vertices;
    auto cut = [&](int a, int b) {
        const int  lo = std::min(a, b), hi = std::max(a, b);
        const auto [it, inserted] = cut_vertices.try_emplace(size_t(lo) * mesh.vertices.size() + size_t(hi), int(out.vertices.size()));
        if (inserted) {
            const float t = float(distance[lo] / (distance[lo] - distance[hi]));
            out.vertices.emplace_back(out.vertices[lo] + t * (out.vertices[hi] - out.vertices[lo]));
            distance.push_back(0.);
        }
        return it->second;
    };

    std::vector<stl_triangle_vertex_indices> upper, lower;
    auto add_fan = [](std::vector<stl_triangle_vertex_indices> &to, const std::array<int, 4> &polygon, int size) {
        for (int i = 1; i + 1 < size; ++i)
            to.emplace_back(polygon[0], polygon[i], polygon[i + 1]);
    };

    for (const stl_triangle_vertex_indices &face : mesh.indices) {
        const std::array<double, 3> d{ distance[face[0]], distance[face[1]], distance[face[2]] };
        if (d[0] == 0. && d[1] == 0. && d[2] == 0.) {
            // A face lying on the plane goes with the side it faces, which extrudes it.
            const Vec3f &p0 = mesh.vertices[face[0]];
            const Vec3f  n  = (mesh.vertices[face[1]] - p0).cross(mesh.vertices[face[2]] - p0);
            (normal.dot(n.cast<double>()) > 0. ? upper : lower).push_back(face);
        } else if (d[0] >= 0. && d[1] >= 0. && d[2] >= 0.) {
            upper.push_back(face);
        } else if (d[0] <= 0. && d[1] <= 0. && d[2] <= 0.) {
            lower.push_back(face);
        } else {
            std::array<int, 4> up{}, down{};
            int                up_size = 0, down_size = 0;
            for (int i = 0; i < 3; ++i) {
                const int a = face[i], b = face[(i + 1) % 3];
                if (distance[a] >= 0.)
                    up[up_size++] = a;
                if (distance[a] <= 0.)
                    down[down_size++] = a;
                if (distance[a] * distance[b] < 0.) {
                    const int middle = cut(a, b);
                    up[up_size++]     = middle;
                    down[down_size++] = middle;
                }
            }
            add_fan(upper, up, up_size);
            add_fan(lower, down, down_size);
        }
    }

    // The cut contour: edges of the upper side that lie on the plane and have no upper neighbour.
    std::set<std::pair<int, int>> upper_edges;
    for (const stl_triangle_vertex_indices &face : upper)
        for (int i = 0; i < 3; ++i)
            upper_edges.emplace(face[i], face[(i + 1) % 3]);

    std::vector<std::pair<int, int>> contour;
    for (const stl_triangle_vertex_indices &face : upper)
        for (int i = 0; i < 3; ++i) {
            const int a = face[i], b = face[(i + 1) % 3];
            if (distance[a] == 0. && distance[b] == 0. && upper_edges.count({ b, a }) == 0)
                contour.emplace_back(a, b);
        }

    // The upper side gets its own copies of the vertices, moved by `shift`.
    const Vec3f                  move = shift.cast<float>();
    std::unordered_map<int, int> moved_vertices;
    auto moved = [&](int v) {
        const auto [it, inserted] = moved_vertices.try_emplace(v, int(out.vertices.size()));
        if (inserted) {
            const stl_vertex position = out.vertices[v] + move;
            out.vertices.push_back(position);
        }
        return it->second;
    };

    out.indices = std::move(lower);
    out.indices.reserve(out.indices.size() + upper.size() + 2 * contour.size());
    for (const stl_triangle_vertex_indices &face : upper) {
        const int a = moved(face[0]), b = moved(face[1]), c = moved(face[2]);
        out.indices.emplace_back(a, b, c);
    }
    for (const auto &[a, b] : contour) {
        const int moved_a = moved(a), moved_b = moved(b);
        out.indices.emplace_back(moved_b, moved_a, a);
        out.indices.emplace_back(moved_b, a, b);
    }

    its_compactify_vertices(out);
    return out;
}

} // namespace Slic3r
