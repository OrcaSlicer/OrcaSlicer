#include "libslic3r/PathTracer.hpp"
#include "libslic3r/Point.hpp"

#include <admesh/stl.h>
#include <Eigen/Core>

#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <vector>

using namespace Slic3r;

TEST_CASE("Path tracer packs triangle BVH data for the GPU", "[PathTracer]")
{
    PathTraceTriangle triangle;
    triangle.a = Vec3f{-1.0f, -1.0f, 0.0f};
    triangle.b = Vec3f{1.0f, -1.0f, 0.0f};
    triangle.c = Vec3f{0.0f, 1.0f, 0.0f};

    const PathTraceGpuScene scene = build_path_trace_gpu_scene({triangle});
    REQUIRE(scene.triangles.size() == 1);
    REQUIRE(scene.nodes.size() == 1);
    REQUIRE(scene.original_indices.size() == 1);
    REQUIRE(scene.original_indices[0] == 0);
    REQUIRE(scene.nodes[0].left_or_first == 0);
    REQUIRE(scene.nodes[0].count() == 1);
    REQUIRE(scene.nodes[0].bounds_min[0] == -1.0f);
    REQUIRE(scene.nodes[0].bounds_max[1] == 1.0f);
}

TEST_CASE("Path tracer appends mesh triangles", "[PathTracer]")
{
    const std::vector<Vec3f> vertices = {Vec3f{2.0f, 3.0f, 4.0f}, Vec3f{3.0f, 3.0f, 4.0f}, Vec3f{2.0f, 4.0f, 4.0f}};
    const std::vector<Vec3i32> indices = {Vec3i32{0, 1, 2}};

    std::vector<PathTraceTriangle> triangles;
    append_path_trace_triangles(triangles, vertices, indices, Vec3f{0.2f, 0.4f, 0.6f});

    REQUIRE(triangles.size() == 1);
    REQUIRE(triangles[0].a.x() == Catch::Approx(2.0f));
    REQUIRE(triangles[0].b.y() == Catch::Approx(3.0f));
    REQUIRE(triangles[0].c.z() == Catch::Approx(4.0f));
    REQUIRE(triangles[0].albedo.y() == Catch::Approx(0.4f));
}

TEST_CASE("Path tracer packs hierarchical BVH data for many triangles", "[PathTracer]")
{
    std::vector<PathTraceTriangle> triangles;
    for (int i = 0; i < 10; ++i) {
        PathTraceTriangle tri;
        tri.a = Vec3f{float(i), 0.0f, 0.0f};
        tri.b = Vec3f{float(i) + 1.0f, 0.0f, 0.0f};
        tri.c = Vec3f{float(i), 1.0f, 0.0f};
        triangles.push_back(tri);
    }
    const PathTraceGpuScene scene = build_path_trace_gpu_scene(triangles);
    REQUIRE(scene.triangles.size() == 10);
    REQUIRE(scene.nodes.size() > 1);
    REQUIRE(scene.nodes[0].count() == 0);
    REQUIRE(scene.nodes[0].left_or_first >= 0);
}

TEST_CASE("Path tracer packs transparent triangles and preserves opacity for GPU", "[PathTracer]")
{
    std::vector<PathTraceTriangle> triangles;
    const std::vector<Vec3f> vertices = {Vec3f{0.0f, 0.0f, 0.0f}, Vec3f{1.0f, 0.0f, 0.0f}, Vec3f{0.0f, 1.0f, 0.0f}};
    const std::vector<Vec3i32> indices = {Vec3i32{0, 1, 2}};

    append_path_trace_triangles(triangles, vertices, indices, Vec4f{0.8f, 0.2f, 0.1f, 0.45f});

    REQUIRE(triangles.size() == 1);
    REQUIRE(triangles[0].albedo.x() == Catch::Approx(0.8f));
    REQUIRE(triangles[0].albedo.w() == Catch::Approx(0.45f));

    const PathTraceGpuScene scene = build_path_trace_gpu_scene(triangles);
    REQUIRE(scene.triangles.size() == 1);
    REQUIRE(scene.shadings[0].albedo[0] == Catch::Approx(0.8f));
    REQUIRE(scene.shadings[0].albedo[3] == Catch::Approx(0.45f));
    REQUIRE(scene.triangles[0].c[3] == Catch::Approx(0.45f));
}
TEST_CASE("Path tracer packs split axis correctly for small nodes", "[PathTracer]")
{
    std::vector<PathTraceTriangle> triangles;
    for (int i = 0; i < 8; ++i) {
        PathTraceTriangle tri;
        float z = float(i) * 2.0f;
        tri.a = Vec3f{0.0f, 0.0f, z};
        tri.b = Vec3f{0.1f, 0.0f, z};
        tri.c = Vec3f{0.0f, 0.1f, z};
        triangles.push_back(tri);
    }
    const PathTraceGpuScene scene = build_path_trace_gpu_scene(triangles);
    REQUIRE(scene.triangles.size() == 8);
    REQUIRE(!scene.nodes.empty());
    REQUIRE(scene.nodes[0].count() == 0);
    REQUIRE(scene.nodes[0].split_axis() == 2);
}

TEST_CASE("Path tracer GPU scene build honors cancellation", "[PathTracer]")
{
    PathTraceTriangle triangle;
    triangle.a = Vec3f{-1.0f, -1.0f, 0.0f};
    triangle.b = Vec3f{1.0f, -1.0f, 0.0f};
    triangle.c = Vec3f{0.0f, 1.0f, 0.0f};

    std::atomic<bool> cancel_token{true};
    const PathTraceGpuScene scene = build_path_trace_gpu_scene({triangle}, &cancel_token);
    REQUIRE(scene.nodes.empty());
    REQUIRE(scene.triangles.empty());
}

TEST_CASE("Path tracer encodes unit vectors in 32 bits", "[PathTracer]")
{
    const Vec3f direction = GENERATE(Vec3f{0.0f, 0.0f, 1.0f}, Vec3f{0.0f, 0.0f, -1.0f}, Vec3f{1.0f, 0.0f, 0.0f},
                                     Vec3f{0.3f, -0.5f, 0.8f}, Vec3f{-0.7f, 0.2f, -0.6f}, Vec3f{-0.1f, -0.9f, -0.2f});
    const Vec3f unit = direction.normalized();
    const Vec3f decoded = unpack_unit_vector_oct(pack_unit_vector_oct(unit));
    REQUIRE_THAT(decoded.x(), Catch::Matchers::WithinAbs(unit.x(), 1e-3));
    REQUIRE_THAT(decoded.y(), Catch::Matchers::WithinAbs(unit.y(), 1e-3));
    REQUIRE_THAT(decoded.z(), Catch::Matchers::WithinAbs(unit.z(), 1e-3));
}

TEST_CASE("Path tracer falls back to +Z when encoding degenerate unit vectors", "[PathTracer]")
{
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const Vec3f bad = GENERATE_COPY(Vec3f{0.0f, 0.0f, 0.0f}, Vec3f{nan, 0.0f, 1.0f});
    const Vec3f decoded = unpack_unit_vector_oct(pack_unit_vector_oct(bad));
    REQUIRE(decoded.allFinite());
    REQUIRE_THAT(decoded.x(), Catch::Matchers::WithinAbs(0.0, 1e-3));
    REQUIRE_THAT(decoded.y(), Catch::Matchers::WithinAbs(0.0, 1e-3));
    REQUIRE_THAT(decoded.z(), Catch::Matchers::WithinAbs(1.0, 1e-3));
}

TEST_CASE("Path tracer packs shading normals only on request", "[PathTracer]")
{
    PathTraceTriangle triangle;
    triangle.a = Vec3f{-1.0f, -1.0f, 0.0f};
    triangle.b = Vec3f{1.0f, -1.0f, 0.0f};
    triangle.c = Vec3f{0.0f, 1.0f, 0.0f};

    const PathTraceGpuScene with_normals = build_path_trace_gpu_scene({triangle});
    REQUIRE(with_normals.normals.size() == with_normals.triangles.size());

    const PathTraceGpuScene without_normals = build_path_trace_gpu_scene({triangle}, nullptr, false);
    REQUIRE(without_normals.triangles.size() == 1);
    REQUIRE(without_normals.normals.empty());
}

TEST_CASE("Path tracer smooths normals across shallow folds and keeps sharp edges", "[PathTracer]")
{
    // Two triangles sharing the edge from (0, 0, 0) to (0, 1, 0), the second one folded about it.
    const auto fold = [](float degrees, bool smooth_normals = true) {
        const float angle = degrees * 3.14159265f / 180.0f;
        const std::vector<Vec3f> vertices = {Vec3f{0.0f, 0.0f, 0.0f}, Vec3f{0.0f, 1.0f, 0.0f}, Vec3f{-1.0f, 0.5f, 0.0f},
                                             Vec3f{std::cos(angle), 0.5f, std::sin(angle)}};
        const std::vector<Vec3i32> indices = {Vec3i32{0, 1, 2}, Vec3i32{1, 0, 3}};
        std::vector<PathTraceTriangle> triangles;
        append_path_trace_triangles(triangles, vertices, indices, Vec3f{0.5f, 0.5f, 0.5f}, smooth_normals);
        return triangles;
    };

    SECTION("a 3 degree fold shades smooth across the shared edge")
    {
        const std::vector<PathTraceTriangle> triangles = fold(3.0f);
        REQUIRE(triangles.size() == 2);
        REQUIRE(triangles[0].smooth);
        // The shared vertex (0, 0, 0) is corner a of the first triangle and b of the second.
        const Vec3f first = unpack_unit_vector_oct(triangles[0].vertex_normals[0]);
        const Vec3f second = unpack_unit_vector_oct(triangles[1].vertex_normals[1]);
        REQUIRE_THAT(first.dot(second), Catch::Matchers::WithinAbs(1.0, 1e-3));
        // Halfway between the two faces, so it leans 1.5 degrees off the flat one.
        REQUIRE_THAT(first.z(), Catch::Matchers::WithinAbs(std::cos(1.5f * 3.14159265f / 180.0f), 1e-3));
        // The corner the faces do not share keeps the face normal.
        REQUIRE_THAT(unpack_unit_vector_oct(triangles[0].vertex_normals[2]).z(), Catch::Matchers::WithinAbs(1.0, 1e-3));
    }

    SECTION("20 degree and 60 degree folds keep the edge sharp (5 degree crease threshold)")
    {
        for (float deg : {20.0f, 60.0f}) {
            const std::vector<PathTraceTriangle> triangles = fold(deg);
            const Vec3f first = unpack_unit_vector_oct(triangles[0].vertex_normals[0]);
            REQUIRE_THAT(first.z(), Catch::Matchers::WithinAbs(1.0, 1e-3));
        }
    }

    SECTION("a 3-decimal quantized thin sliver adjacent to a thick flat face aligns to the flat normal")
    {
        // Large flat face (height 10 mm) sharing edge (0,0,0)-(10,0,0) with a 0.05 mm thin sliver
        // whose third vertex is perturbed by 0.001 mm in Z (~1.15 deg tilt without alignment).
        indexed_triangle_set its;
        its.vertices = {
            Vec3f{0.0f, 0.0f, 0.0f},
            Vec3f{10.0f, 0.0f, 0.0f},
            Vec3f{5.0f, 10.0f, 0.0f},
            Vec3f{5.0f, -0.05f, 0.001f},
        };
        its.indices = {
            Vec3i32{0, 1, 2}, // thick flat face, normal +Z
            Vec3i32{1, 0, 3}, // thin sliver tilted ~1.15 deg by 0.001 mm rounding
        };
        std::vector<PathTraceTriangle> triangles;
        append_path_trace_triangles(triangles, its, Vec4f{0.5f, 0.5f, 0.5f, 1.0f}, true);
        REQUIRE(triangles.size() == 2);
        REQUIRE(triangles[1].smooth);
        // The sliver's unshared vertex (corner 2) must be aligned to +Z (not tilted by ~1.15 deg).
        const Vec3f sliver_tip_n = unpack_unit_vector_oct(triangles[1].vertex_normals[2]);
        REQUIRE_THAT(sliver_tip_n.z(), Catch::Matchers::WithinAbs(1.0, 1e-4));
        REQUIRE_THAT(std::abs(sliver_tip_n.y()), Catch::Matchers::WithinAbs(0.0, 1e-3));
    }

    SECTION("without smooth normals every triangle shades flat")
    {
        const std::vector<PathTraceTriangle> triangles = fold(3.0f, false);
        REQUIRE(triangles.size() == 2);
        REQUIRE_FALSE(triangles[0].smooth);
        REQUIRE_FALSE(triangles[1].smooth);
    }
}

namespace {

// A bead 10 mm long along x at mid height 0.1 mm, 0.45 mm wide and 0.2 mm high: round sides of
// radius 0.1 mm either side of a flat top 0.25 mm wide.
PathTraceBead test_bead(const Vec3f& offset = Vec3f::Zero())
{
    PathTraceBead bead;
    bead.p0 = offset + Vec3f{0.0f, 0.0f, 0.1f};
    bead.p1 = offset + Vec3f{10.0f, 0.0f, 0.1f};
    bead.width = 0.45f;
    bead.height = 0.2f;
    return bead;
}

// Distance from the surface of a bead in double: from the segment in the plane of the bead, less the
// half width of its flat top, then from that region less the radius.
double reference_bead_distance(const PathTraceBead& bead, const Vec3d& p)
{
    const Vec3d axis = (bead.p1 - bead.p0).cast<double>().normalized();
    const double length = (bead.p1 - bead.p0).cast<double>().norm();
    const Vec3d right = Vec3d{axis.y(), -axis.x(), 0.0}.normalized();
    const Vec3d up = right.cross(axis);
    const Vec3d q = p - bead.p0.cast<double>();
    const double x = q.dot(axis);
    const double dl = std::hypot(x - std::clamp(x, 0.0, length), q.dot(right));
    return std::hypot(std::max(dl - double(bead.flat_half_width()), 0.0), q.dot(up)) - double(bead.radius());
}

} // namespace

TEST_CASE("Path tracer bead bounds enclose the bead tightly", "[PathTracer]")
{
    const PathTraceBead bead = test_bead();
    Vec3f lo, hi;
    path_trace_bead_bounds(bead, lo, hi);
    // Half the width past the ends and to the sides, half the height above and below.
    REQUIRE_THAT(lo.x(), Catch::Matchers::WithinAbs(-0.225, 1e-6));
    REQUIRE_THAT(hi.x(), Catch::Matchers::WithinAbs(10.225, 1e-5));
    REQUIRE_THAT(hi.y(), Catch::Matchers::WithinAbs(0.225, 1e-6));
    REQUIRE_THAT(lo.z(), Catch::Matchers::WithinAbs(0.0, 1e-6));
    REQUIRE_THAT(hi.z(), Catch::Matchers::WithinAbs(0.2, 1e-6));

    // A diagonal bead: its round ends reach half the width past each end point in x and y.
    PathTraceBead diagonal = bead;
    diagonal.p1 = Vec3f{3.0f, 4.0f, 0.1f};
    path_trace_bead_bounds(diagonal, lo, hi);
    REQUIRE_THAT(lo.x(), Catch::Matchers::WithinAbs(-0.225, 1e-6));
    REQUIRE_THAT(hi.y(), Catch::Matchers::WithinAbs(4.225, 1e-5));
    REQUIRE_THAT(hi.z(), Catch::Matchers::WithinAbs(0.2, 1e-6));
}

TEST_CASE("Path tracer builds a BVH over bead bounds", "[PathTracer]")
{
    // A wall of 20 layers of 50 beads, each 1 mm long.
    std::vector<PathTraceBead> beads;
    for (int layer = 0; layer < 20; ++layer)
        for (int i = 0; i < 50; ++i) {
            PathTraceBead bead = test_bead(Vec3f{float(i), 0.0f, 0.2f * float(layer)});
            bead.p1 = bead.p0 + Vec3f{1.0f, 0.0f, 0.0f};
            bead.albedo = Vec4f{0.1f, 0.2f, 0.3f, 0.5f};
            beads.push_back(bead);
        }
    const PathTraceGpuScene scene = build_path_trace_gpu_scene(beads);
    REQUIRE(scene.triangles.size() == beads.size());
    REQUIRE(scene.original_indices.size() == beads.size());
    REQUIRE(scene.normals.empty());
    REQUIRE(scene.nodes.size() > 1);

    // Every bead sits in one leaf, whose box holds its bounds.
    std::vector<int> seen(beads.size(), 0);
    for (const PathTraceGpuNode& node : scene.nodes) {
        if (!node.is_leaf())
            continue;
        for (uint32_t slot = uint32_t(node.left_or_first); slot < uint32_t(node.left_or_first) + node.count(); ++slot) {
            const size_t source = scene.original_indices[slot];
            ++seen[source];
            Vec3f lo, hi;
            path_trace_bead_bounds(beads[source], lo, hi);
            for (int axis = 0; axis < 3; ++axis) {
                REQUIRE(node.bounds_min[axis] <= lo[axis]);
                REQUIRE(node.bounds_max[axis] >= hi[axis]);
            }
            // Packed with start p0, unit segment axis, flat half width, radius, length, and opacity.
            const PathTraceGpuTriangle& packed = scene.triangles[slot];
            REQUIRE_THAT(packed.a[0], Catch::Matchers::WithinAbs(beads[source].p0.x(), 1e-6));
            REQUIRE_THAT(packed.b[0], Catch::Matchers::WithinAbs(1.0, 1e-6));
            REQUIRE_THAT(packed.b[1], Catch::Matchers::WithinAbs(0.0, 1e-6));
            REQUIRE_THAT(packed.b[2], Catch::Matchers::WithinAbs(0.0, 1e-6));
            REQUIRE_THAT(packed.c[0], Catch::Matchers::WithinAbs(0.125, 1e-6));
            REQUIRE_THAT(packed.c[1], Catch::Matchers::WithinAbs(0.1, 1e-6));
            REQUIRE_THAT(packed.c[2], Catch::Matchers::WithinAbs(1.0, 1e-6));
            REQUIRE_THAT(packed.c[3], Catch::Matchers::WithinAbs(0.5, 1e-6));
            REQUIRE_THAT(scene.shadings[slot].albedo[2], Catch::Matchers::WithinAbs(0.3, 1e-6));
        }
    }
    for (int count : seen)
        REQUIRE(count == 1);

    std::atomic<bool> cancel_token{true};
    REQUIRE(build_path_trace_gpu_scene(beads, &cancel_token).nodes.empty());
}

TEST_CASE("Path tracer intersects a bead exactly", "[PathTracer]")
{
    const PathTraceBead bead = test_bead();
    float t_in = 0.0f;
    float t_out = 0.0f;

    SECTION("from above: the flat top at the top of the layer, crossed through its height")
    {
        REQUIRE(intersect_path_trace_bead(bead, Vec3f{5.0f, 0.05f, 10.0f}, -Vec3f::UnitZ(), t_in, t_out));
        REQUIRE_THAT(t_in, Catch::Matchers::WithinAbs(9.8, 1e-5));
        REQUIRE_THAT(t_out - t_in, Catch::Matchers::WithinAbs(0.2, 1e-5));
        REQUIRE_THAT(path_trace_bead_normal(bead, Vec3f{5.0f, 0.05f, 0.2f}).z(), Catch::Matchers::WithinAbs(1.0, 1e-6));
    }
    SECTION("from above over a round side: the half circle")
    {
        // 0.05 mm out from the flat top, the side lies sqrt(0.1^2 - 0.05^2) above mid height.
        REQUIRE(intersect_path_trace_bead(bead, Vec3f{5.0f, 0.175f, 10.0f}, -Vec3f::UnitZ(), t_in, t_out));
        const float side = std::sqrt(0.01f - 0.0025f);
        REQUIRE_THAT(t_in, Catch::Matchers::WithinAbs(9.9 - side, 1e-5));
        REQUIRE_THAT(t_out - t_in, Catch::Matchers::WithinAbs(2.0 * side, 1e-5));
        const Vec3f n = path_trace_bead_normal(bead, Vec3f{5.0f, 0.175f, 10.0f - t_in});
        REQUIRE_THAT(n.y(), Catch::Matchers::WithinAbs(0.5, 1e-4));
        REQUIRE_THAT(n.z(), Catch::Matchers::WithinAbs(side / 0.1, 1e-4));
    }
    SECTION("across at mid height: through the whole width")
    {
        REQUIRE(intersect_path_trace_bead(bead, Vec3f{5.0f, -3.0f, 0.1f}, Vec3f::UnitY(), t_in, t_out));
        REQUIRE_THAT(t_in, Catch::Matchers::WithinAbs(3.0 - 0.225, 1e-5));
        REQUIRE_THAT(t_out - t_in, Catch::Matchers::WithinAbs(0.45, 1e-5));
    }
    SECTION("along the axis: through both round ends")
    {
        REQUIRE(intersect_path_trace_bead(bead, Vec3f{-5.0f, 0.0f, 0.1f}, Vec3f::UnitX(), t_in, t_out));
        REQUIRE_THAT(t_in, Catch::Matchers::WithinAbs(5.0 - 0.225, 1e-5));
        REQUIRE_THAT(t_out - t_in, Catch::Matchers::WithinAbs(10.45, 1e-4));
        REQUIRE_THAT(path_trace_bead_normal(bead, Vec3f{-0.225f, 0.0f, 0.1f}).x(), Catch::Matchers::WithinAbs(-1.0, 1e-6));
    }
    SECTION("from inside: entered behind the origin, left ahead of it")
    {
        REQUIRE(intersect_path_trace_bead(bead, Vec3f{5.0f, 0.0f, 0.1f}, Vec3f::UnitZ(), t_in, t_out));
        REQUIRE_THAT(t_in, Catch::Matchers::WithinAbs(-0.1, 1e-5));
        REQUIRE_THAT(t_out, Catch::Matchers::WithinAbs(0.1, 1e-5));
    }
    SECTION("beside, above, and over the corner of a round end: misses")
    {
        REQUIRE_FALSE(intersect_path_trace_bead(bead, Vec3f{5.0f, 0.23f, 10.0f}, -Vec3f::UnitZ(), t_in, t_out));
        REQUIRE_FALSE(intersect_path_trace_bead(bead, Vec3f{-5.0f, 0.0f, 0.21f}, Vec3f::UnitX(), t_in, t_out));
        // Inside the corner of the box around the end, outside the round end.
        REQUIRE_FALSE(intersect_path_trace_bead(bead, Vec3f{-0.2f, 0.2f, 10.0f}, -Vec3f::UnitZ(), t_in, t_out));
    }
}

TEST_CASE("Path tracer bead intersection agrees with the distance to the bead", "[PathTracer]")
{
    // Also far from the origin, as on a large bed seen from far away: the intersection takes the ray
    // relative to the bead's start to keep its precision.
    const Vec3f offset = GENERATE(Vec3f{0.0f, 0.0f, 0.0f}, Vec3f{250.0f, 230.0f, 120.0f});
    PathTraceBead bead = test_bead(offset);
    bead.p1 = bead.p0 + Vec3f{1.5f, 0.8f, 0.0f};
    const Vec3f center = 0.5f * (bead.p0 + bead.p1);

    uint32_t state = 12345u;
    const auto uniform = [&state]() {
        state = state * 1664525u + 1013904223u;
        return float(state >> 8) / 16777216.0f;
    };
    int hits = 0;
    for (int i = 0; i < 2000; ++i) {
        // Rays from 300 mm away towards points around the bead.
        const Vec3f target = center + Vec3f{2.0f * uniform() - 1.0f, 2.0f * uniform() - 1.0f, 0.3f * (2.0f * uniform() - 1.0f)};
        const float z = 2.0f * uniform() - 1.0f;
        const float phi = 6.2831853f * uniform();
        const Vec3f dir = -Vec3f{std::sqrt(1.0f - z * z) * std::cos(phi), std::sqrt(1.0f - z * z) * std::sin(phi), z};
        const Vec3f origin = target - 300.0f * dir;
        float t_in = 0.0f;
        float t_out = 0.0f;
        const bool hit = intersect_path_trace_bead(bead, origin, dir, t_in, t_out);
        // Sphere trace the ray in double to find where it enters.
        const Vec3d o = origin.cast<double>();
        const Vec3d d = dir.cast<double>();
        double entry = -1.0;
        for (double t = 298.0; t < 302.0;) {
            const double f = reference_bead_distance(bead, o + t * d);
            if (f < 1e-7) {
                entry = t;
                break;
            }
            t += std::max(f, 1e-7);
        }
        if (entry < 0.0) {
            // A miss; a hit there can only be a graze.
            if (hit)
                REQUIRE(reference_bead_distance(bead, o + double(t_in) * d) < 2e-4);
            continue;
        }
        ++hits;
        if (!hit) {
            // Only a graze may be missed: a millimetre on, the ray is outside again or barely inside.
            REQUIRE(reference_bead_distance(bead, o + (entry + 1e-3) * d) > -1e-4);
            continue;
        }
        // The hit lies on the surface within the tolerance of the Newton steps, 1e-4 mm, and the float
        // precision of a ray 300 mm long; along a grazing ray that precision stretches.
        REQUIRE_THAT(reference_bead_distance(bead, o + double(t_in) * d), Catch::Matchers::WithinAbs(0.0, 1.5e-4));
        REQUIRE_THAT(t_in, Catch::Matchers::WithinAbs(entry, 2e-3));
        REQUIRE(t_out >= t_in);
        const Vec3f n = path_trace_bead_normal(bead, origin + t_in * dir);
        REQUIRE_THAT(n.norm(), Catch::Matchers::WithinAbs(1.0, 1e-5));
        // Facing the ray where it enters.
        REQUIRE(n.dot(dir) <= 1e-3f);
    }
    REQUIRE(hits > 100);
}

namespace {

void verify_bvh_invariants(const PathTraceGpuScene& scene, size_t expected_prims)
{
    REQUIRE(scene.triangles.size() == expected_prims);
    REQUIRE(scene.original_indices.size() == expected_prims);
    REQUIRE(!scene.nodes.empty());

    std::vector<uint8_t> seen_prims(expected_prims, 0);
    for (uint32_t orig : scene.original_indices) {
        REQUIRE(size_t(orig) < expected_prims);
        REQUIRE(seen_prims[orig] == 0);
        seen_prims[orig] = 1;
    }

    std::vector<uint8_t> seen_nodes(scene.nodes.size(), 0);
    std::vector<uint32_t> stack{0};
    size_t leaf_prim_sum = 0;
    size_t visited_nodes = 0;
    while (!stack.empty()) {
        const uint32_t idx = stack.back();
        stack.pop_back();
        REQUIRE(size_t(idx) < scene.nodes.size());
        REQUIRE(seen_nodes[idx] == 0);
        seen_nodes[idx] = 1;
        ++visited_nodes;

        const PathTraceGpuNode& node = scene.nodes[idx];
        for (int a = 0; a < 3; ++a)
            REQUIRE(node.bounds_min[a] <= node.bounds_max[a]);

        if (node.is_leaf()) {
            REQUIRE(node.left_or_first >= 0);
            REQUIRE(size_t(node.left_or_first) + size_t(node.count()) <= expected_prims);
            leaf_prim_sum += size_t(node.count());
        } else {
            REQUIRE(node.left_or_first >= 0);
            const size_t left = size_t(node.left_or_first);
            REQUIRE((left & 1u) == 0u);
            REQUIRE(left + 1 < scene.nodes.size());
            const PathTraceGpuNode& lc = scene.nodes[left];
            const PathTraceGpuNode& rc = scene.nodes[left + 1];
            for (int a = 0; a < 3; ++a) {
                REQUIRE(lc.bounds_min[a] >= node.bounds_min[a] - 1e-4f);
                REQUIRE(lc.bounds_max[a] <= node.bounds_max[a] + 1e-4f);
                REQUIRE(rc.bounds_min[a] >= node.bounds_min[a] - 1e-4f);
                REQUIRE(rc.bounds_max[a] <= node.bounds_max[a] + 1e-4f);
            }
            stack.push_back(uint32_t(left));
            stack.push_back(uint32_t(left + 1));
        }
    }
    REQUIRE(visited_nodes == (scene.nodes.size() > 1 ? scene.nodes.size() - 1 : 1));
    REQUIRE(leaf_prim_sum == expected_prims);
}

} // namespace

TEST_CASE("Path tracer parallel BVH build preserves invariants across large triangle and bead scenes", "[PathTracer]")
{
    uint32_t state = 987654321u;
    const auto uniform = [&state]() {
        state = state * 1664525u + 1013904223u;
        return float(state >> 8) / 16777216.0f;
    };

    SECTION("Large triangle mesh (> parallel bin and partition thresholds)")
    {
        constexpr size_t n = 100000;
        std::vector<PathTraceTriangle> triangles;
        triangles.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            PathTraceTriangle tri;
            const Vec3f base{uniform() * 200.0f, uniform() * 200.0f, uniform() * 50.0f};
            tri.a = base;
            tri.b = base + Vec3f{0.5f + uniform() * 0.5f, 0.1f, 0.0f};
            tri.c = base + Vec3f{0.1f, 0.5f + uniform() * 0.5f, 0.2f};
            tri.smooth = (i % 3) != 0;
            tri.vertex_normals = {uint32_t(i & 0xFFFFu), uint32_t((i + 1) & 0xFFFFu), uint32_t((i + 2) & 0xFFFFu)};
            triangles.push_back(tri);
        }

        const PathTraceGpuScene scene = build_path_trace_gpu_scene(triangles, nullptr, true);
        verify_bvh_invariants(scene, n);
        REQUIRE(scene.normals.size() == n);
        for (size_t i = 0; i < n; ++i) {
            const PathTraceTriangle& src = triangles[scene.original_indices[i]];
            REQUIRE(scene.normals[i][0] == src.vertex_normals[0]);
            REQUIRE(scene.normals[i][3] == (src.smooth ? 1u : 0u));
        }

        std::atomic<bool> cancel_token{true};
        const PathTraceGpuScene cancelled = build_path_trace_gpu_scene(triangles, &cancel_token, true);
        REQUIRE(cancelled.nodes.empty());
        REQUIRE(cancelled.triangles.empty());
    }

    SECTION("Large bead set (> parallel bin and partition thresholds)")
    {
        constexpr size_t n = 80000;
        std::vector<PathTraceBead> beads;
        beads.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            PathTraceBead bead;
            bead.p0 = Vec3f{uniform() * 220.0f, uniform() * 220.0f, uniform() * 40.0f};
            bead.p1 = bead.p0 + Vec3f{uniform() * 2.0f - 1.0f, uniform() * 2.0f - 1.0f, 0.05f * uniform()};
            bead.width = 0.42f;
            bead.height = 0.20f;
            beads.push_back(bead);
        }

        const PathTraceGpuScene scene = build_path_trace_gpu_scene(beads);
        verify_bvh_invariants(scene, n);
        REQUIRE(scene.normals.empty());
    }
}

TEST_CASE("Path tracer precomputed Kubelka-Munk palette matches analytic sinh/cosh formulation", "[PathTracer]")
{
    constexpr double LAYER_RESIDUAL = 0.015;
    constexpr double LAYER_MAX_EXTINCTION = 16.0;
    constexpr double SAUNDERSON_OUTSIDE = 0.04;
    constexpr double SAUNDERSON_INSIDE = 0.6;

    const auto saunderson_in = [](double x) {
        return x / ((1.0 - SAUNDERSON_OUTSIDE) * (1.0 - SAUNDERSON_INSIDE) + SAUNDERSON_INSIDE * x);
    };

    const std::vector<Vec3f> colors = {
        {0.005f, 0.005f, 0.005f},
        {0.0512695f, 0.0512695f, 0.0512695f}, // greyed layer
        {0.95f, 0.95f, 0.95f},
        {0.85f, 0.72f, 0.04f}, // yellow
        {0.03f, 0.14f, 0.78f}, // blue
        {0.75f, 0.06f, 0.05f}, // red
        {0.25f, 0.55f, 0.35f},
    };
    const std::vector<float> thicknesses = {0.02f, 0.066f, 0.2f, 0.6f, 2.0f, 5.0f};

    for (const Vec3f& col : colors) {
        const PathTraceGpuKmEntry km = compute_path_trace_km_entry(col.x(), col.y(), col.z());
        const double obs_l = std::clamp(0.2126 * double(col.x()) + 0.7152 * double(col.y()) + 0.0722 * double(col.z()), 0.005, 0.995);
        const double td = 0.6 + (3.5 - 0.6) * std::sqrt(obs_l);
        const double l = std::clamp(saunderson_in(obs_l), 0.005, 0.995);
        const double a_l = 1.0 + (1.0 - l) * (1.0 - l) / (2.0 * l);
        const double b_l = std::sqrt(a_l * a_l - 1.0);
        const double scattering = (std::asinh(b_l / LAYER_RESIDUAL) - std::atanh(b_l / a_l)) / (b_l * td);

        for (float thick : thicknesses) {
            for (size_t ch = 0; ch < 3; ++ch) {
                const double c = std::clamp(saunderson_in(double(col[Eigen::Index(ch)])), 0.005, 0.995);
                const double a = 1.0 + (1.0 - c) * (1.0 - c) / (2.0 * c);
                const double b = std::sqrt(a * a - 1.0);
                const double y = std::min(std::min(b * scattering, LAYER_MAX_EXTINCTION) * double(thick), 20.0);
                const double denom = a * std::sinh(y) + b * std::cosh(y);
                const double ref_r = std::sinh(y) / denom;
                const double ref_t = b / denom;

                const float y_fast = std::min(km.k_eff[ch] * thick, 20.0f);
                const float e1 = std::exp(-y_fast);
                const float e2 = e1 * e1;
                const float c2 = km.c[ch] * km.c[ch];
                const float inv_d = 1.0f / (1.0f - c2 * e2);
                const float fast_r = km.c[ch] * (1.0f - e2) * inv_d;
                const float fast_t = (1.0f - c2) * e1 * inv_d;

                REQUIRE_THAT(double(fast_r), Catch::Matchers::WithinAbs(ref_r, 2e-5));
                REQUIRE_THAT(double(fast_t), Catch::Matchers::WithinAbs(ref_t, 2e-5));
            }
        }
    }
}

TEST_CASE("Path tracer precomputes triangle edges and bead axes for GPU packing", "[PathTracer]")
{
    SECTION("Triangles pack (a, b - a, c - a) with tag and opacity")
    {
        PathTraceTriangle tri;
        tri.a = Vec3f{1.5f, -2.0f, 3.25f};
        tri.b = Vec3f{4.5f, 1.0f, 3.25f};
        tri.c = Vec3f{1.5f, 2.0f, 7.25f};
        tri.albedo = Vec4f{0.2f, 0.5f, 0.8f, 0.35f};

        const PathTraceGpuScene scene = build_path_trace_gpu_scene({tri});
        REQUIRE(scene.triangles.size() == 1);
        const PathTraceGpuTriangle& slot = scene.triangles[0];
        const Vec3f e1 = tri.b - tri.a;
        const Vec3f e2 = tri.c - tri.a;
        for (int axis = 0; axis < 3; ++axis) {
            REQUIRE_THAT(slot.a[size_t(axis)], Catch::Matchers::WithinAbs(tri.a[axis], 1e-6));
            REQUIRE_THAT(slot.b[size_t(axis)], Catch::Matchers::WithinAbs(e1[axis], 1e-6));
            REQUIRE_THAT(slot.c[size_t(axis)], Catch::Matchers::WithinAbs(e2[axis], 1e-6));
        }
        REQUIRE_THAT(slot.a[3], Catch::Matchers::WithinAbs(-1.0, 1e-6));
        REQUIRE_THAT(slot.c[3], Catch::Matchers::WithinAbs(0.35, 1e-6));
    }

    SECTION("Beads pack (start, unit_axis, flat_half, radius, len) including degenerate fallback")
    {
        PathTraceBead diagonal;
        diagonal.p0 = Vec3f{10.0f, 20.0f, 0.5f};
        diagonal.p1 = Vec3f{13.0f, 24.0f, 0.5f}; // length = 5, axis = (0.6, 0.8, 0)
        diagonal.width = 0.45f;
        diagonal.height = 0.20f;
        diagonal.albedo = Vec4f{0.9f, 0.3f, 0.1f, 0.65f};

        PathTraceBead degenerate;
        degenerate.p0 = Vec3f{1.0f, 2.0f, 3.0f};
        degenerate.p1 = degenerate.p0; // length = 0 -> unit_axis = (1, 0, 0)
        degenerate.width = 0.40f;
        degenerate.height = 0.20f;
        degenerate.albedo = Vec4f{0.1f, 0.2f, 0.3f, 1.0f};

        const PathTraceGpuScene scene = build_path_trace_gpu_scene({diagonal, degenerate});
        REQUIRE(scene.triangles.size() == 2);
        for (size_t i = 0; i < scene.triangles.size(); ++i) {
            const PathTraceGpuTriangle& slot = scene.triangles[i];
            if (scene.original_indices[i] == 0) {
                REQUIRE_THAT(slot.a[0], Catch::Matchers::WithinAbs(10.0, 1e-6));
                REQUIRE_THAT(slot.a[1], Catch::Matchers::WithinAbs(20.0, 1e-6));
                REQUIRE_THAT(slot.a[2], Catch::Matchers::WithinAbs(0.5, 1e-6));
                REQUIRE_THAT(slot.b[0], Catch::Matchers::WithinAbs(0.6, 1e-6));
                REQUIRE_THAT(slot.b[1], Catch::Matchers::WithinAbs(0.8, 1e-6));
                REQUIRE_THAT(slot.b[2], Catch::Matchers::WithinAbs(0.0, 1e-6));
                REQUIRE_THAT(slot.c[0], Catch::Matchers::WithinAbs(0.125, 1e-6));
                REQUIRE_THAT(slot.c[1], Catch::Matchers::WithinAbs(0.10, 1e-6));
                REQUIRE_THAT(slot.c[2], Catch::Matchers::WithinAbs(5.0, 1e-5));
                REQUIRE_THAT(slot.c[3], Catch::Matchers::WithinAbs(0.65, 1e-6));
            } else {
                REQUIRE_THAT(slot.b[0], Catch::Matchers::WithinAbs(1.0, 1e-6));
                REQUIRE_THAT(slot.b[1], Catch::Matchers::WithinAbs(0.0, 1e-6));
                REQUIRE_THAT(slot.b[2], Catch::Matchers::WithinAbs(0.0, 1e-6));
                REQUIRE_THAT(slot.c[2], Catch::Matchers::WithinAbs(0.0, 1e-6));
            }
        }
    }
}

TEST_CASE("Path tracer small-node exact 3-axis SAH sweep and leaf termination", "[PathTracer]")
{
    SECTION("Exact SAH separates skewed clusters instead of blind median splitting")
    {
        // 10 tight triangles near x = 0 and 2 far triangles near x = 100.
        // A blind median split (6/6) drags a child box across [0, 100]; exact SAH splits 10 vs 2.
        std::vector<PathTraceTriangle> triangles;
        for (int i = 0; i < 10; ++i) {
            PathTraceTriangle tri;
            const float x = float(i) * 0.05f;
            tri.a = Vec3f{x, 0.0f, 0.0f};
            tri.b = Vec3f{x + 0.02f, 0.0f, 0.0f};
            tri.c = Vec3f{x, 0.02f, 0.0f};
            triangles.push_back(tri);
        }
        for (int i = 0; i < 2; ++i) {
            PathTraceTriangle tri;
            const float x = 100.0f + float(i) * 0.05f;
            tri.a = Vec3f{x, 0.0f, 0.0f};
            tri.b = Vec3f{x + 0.02f, 0.0f, 0.0f};
            tri.c = Vec3f{x, 0.02f, 0.0f};
            triangles.push_back(tri);
        }

        const PathTraceGpuScene scene = build_path_trace_gpu_scene(triangles);
        verify_bvh_invariants(scene, triangles.size());
        REQUIRE_FALSE(scene.nodes[0].is_leaf());
        REQUIRE(scene.nodes[0].split_axis() == 0);

        const size_t left_idx = size_t(scene.nodes[0].left_or_first);
        const PathTraceGpuNode& lc = scene.nodes[left_idx];
        const PathTraceGpuNode& rc = scene.nodes[left_idx + 1];
        // Child bounds must be disjoint around the 10-vs-2 gap rather than spanning [0, 100].
        REQUIRE(lc.bounds_max[0] < 1.0f);
        REQUIRE(rc.bounds_min[0] > 99.0f);
        REQUIRE(rc.is_leaf());
        REQUIRE(rc.count() == 2);
    }

    SECTION("SAH terminates overlapping small triangle nodes up to 8 primitives")
    {
        std::vector<PathTraceTriangle> overlapping;
        for (int i = 0; i < 6; ++i) {
            PathTraceTriangle tri;
            const float eps = float(i) * 1e-3f;
            tri.a = Vec3f{eps, 0.0f, 0.0f};
            tri.b = Vec3f{10.0f, eps, 0.0f};
            tri.c = Vec3f{0.0f, 10.0f, eps};
            overlapping.push_back(tri);
        }

        const PathTraceGpuScene scene = build_path_trace_gpu_scene(overlapping);
        verify_bvh_invariants(scene, overlapping.size());
        REQUIRE(scene.nodes.size() == 1);
        REQUIRE(scene.nodes[0].is_leaf());
        REQUIRE(scene.nodes[0].count() == 6);
    }

    SECTION("Bead BVH keeps leaf_bead_count == 1 even when beads overlap")
    {
        std::vector<PathTraceBead> overlapping;
        for (int i = 0; i < 6; ++i) {
            PathTraceBead bead = test_bead(Vec3f{float(i) * 1e-3f, 0.0f, 0.0f});
            overlapping.push_back(bead);
        }

        const PathTraceGpuScene scene = build_path_trace_gpu_scene(overlapping);
        verify_bvh_invariants(scene, overlapping.size());
        size_t leaf_count = 0;
        for (const PathTraceGpuNode& node : scene.nodes) {
            if (node.is_leaf()) {
                REQUIRE(node.count() == 1);
                ++leaf_count;
            }
        }
        REQUIRE(leaf_count == overlapping.size());
    }
}

TEST_CASE("Path tracer bounded pre-splitting subdivides outlier diagonal triangles disjointly", "[PathTracer]")
{
    std::vector<PathTraceTriangle> triangles;
    // 100 small detail triangles (~0.5 mm).
    for (int i = 0; i < 100; ++i) {
        PathTraceTriangle tri;
        const float x = float(i % 10) * 1.0f;
        const float y = float(i / 10) * 1.0f;
        tri.a = Vec3f{x, y, 0.0f};
        tri.b = Vec3f{x + 0.5f, y, 0.0f};
        tri.c = Vec3f{x, y + 0.5f, 0.0f};
        tri.albedo = Vec4f{0.6f, 0.6f, 0.6f, 1.0f};
        triangles.push_back(tri);
    }

    // Huge diagonal outlier with uniform smooth vertex normals (flat CAD face -> must split).
    const Vec3f flat_n = Vec3f{0.0f, 0.0f, 1.0f};
    const uint32_t packed_flat_n = pack_unit_vector_oct(flat_n);

    PathTraceTriangle outlier0;
    outlier0.a = Vec3f{0.0f, 0.0f, 0.0f};
    outlier0.b = Vec3f{50.0f, 40.0f, 30.0f};
    outlier0.c = Vec3f{50.0f, 0.0f, 40.0f};
    outlier0.albedo = Vec4f{0.8f, 0.2f, 0.1f, 0.4f};
    outlier0.smooth = true;
    outlier0.vertex_normals = {packed_flat_n, packed_flat_n, packed_flat_n};
    const uint32_t outlier0_idx = uint32_t(triangles.size());
    triangles.push_back(outlier0);

    // Huge diagonal flat outlier (smooth = false -> must split).
    PathTraceTriangle outlier1 = outlier0;
    outlier1.a = Vec3f{0.0f, 50.0f, 0.0f};
    outlier1.b = Vec3f{50.0f, 50.0f, 40.0f};
    outlier1.c = Vec3f{50.0f, 10.0f, 30.0f};
    outlier1.albedo = Vec4f{0.1f, 0.5f, 0.9f, 0.7f};
    outlier1.smooth = false;
    outlier1.vertex_normals = {};
    const uint32_t outlier1_idx = uint32_t(triangles.size());
    triangles.push_back(outlier1);

    // Huge diagonal smooth outlier with VARYING vertex normals -> must NOT split
    // (preserves exact linear normal interpolation and Hanika lift on curved/filleted faces).
    const Vec3f n0 = Vec3f{0.0f, 0.0f, 1.0f}.normalized();
    const Vec3f n1 = Vec3f{0.3f, 0.0f, 0.95f}.normalized();
    const Vec3f n2 = Vec3f{0.0f, 0.3f, 0.95f}.normalized();
    PathTraceTriangle varying_smooth = outlier0;
    varying_smooth.a = Vec3f{60.0f, 0.0f, 0.0f};
    varying_smooth.b = Vec3f{110.0f, 40.0f, 30.0f};
    varying_smooth.c = Vec3f{110.0f, 0.0f, 40.0f};
    varying_smooth.smooth = true;
    varying_smooth.vertex_normals = {pack_unit_vector_oct(n0), pack_unit_vector_oct(n1), pack_unit_vector_oct(n2)};
    const uint32_t varying_smooth_idx = uint32_t(triangles.size());
    triangles.push_back(varying_smooth);

    const size_t orig_count = triangles.size();
    const PathTraceGpuScene scene = build_path_trace_gpu_scene(triangles, nullptr, true, true);

    // Must split outliers within the bounded +12.5% triangle budget.
    REQUIRE(scene.triangles.size() > orig_count);
    REQUIRE(scene.triangles.size() <= orig_count + orig_count / 8);
    REQUIRE(scene.normals.size() == scene.triangles.size());
    REQUIRE(scene.shadings.size() == scene.triangles.size());
    REQUIRE(scene.original_indices.size() == scene.triangles.size());

    // Verify BVH structure and even-aligned child pairs over the expanded primitive list.
    std::vector<uint8_t> seen_nodes(scene.nodes.size(), 0);
    std::vector<uint32_t> stack{0};
    size_t leaf_prim_sum = 0;
    size_t visited_nodes = 0;
    while (!stack.empty()) {
        const uint32_t idx = stack.back();
        stack.pop_back();
        REQUIRE(size_t(idx) < scene.nodes.size());
        REQUIRE(seen_nodes[idx] == 0);
        seen_nodes[idx] = 1;
        ++visited_nodes;
        const PathTraceGpuNode& node = scene.nodes[idx];
        if (node.is_leaf()) {
            leaf_prim_sum += size_t(node.count());
        } else {
            const size_t left = size_t(node.left_or_first);
            REQUIRE((left & 1u) == 0u);
            stack.push_back(uint32_t(left));
            stack.push_back(uint32_t(left + 1));
        }
    }
    REQUIRE(visited_nodes == scene.nodes.size() - 1);
    REQUIRE(leaf_prim_sum == scene.triangles.size());

    // Verify area, winding, opacity, smooth normal interpolation, and AABB shrinkage on outlier0.
    const Vec3f orig_cross = (outlier0.b - outlier0.a).cross(outlier0.c - outlier0.a);
    const double orig_area = 0.5 * double(orig_cross.norm());
    const Vec3f orig_unit_n = orig_cross.normalized();
    const Vec3f orig_min = outlier0.a.cwiseMin(outlier0.b).cwiseMin(outlier0.c);
    const Vec3f orig_max = outlier0.a.cwiseMax(outlier0.b).cwiseMax(outlier0.c);
    const Vec3f orig_d = orig_max - orig_min;
    const float orig_half_area = orig_d.x() * orig_d.y() + orig_d.y() * orig_d.z() + orig_d.z() * orig_d.x();

    size_t sub_count = 0;
    double sub_area_sum = 0.0;
    float max_sub_half_area = 0.0f;
    for (size_t i = 0; i < scene.triangles.size(); ++i) {
        REQUIRE(scene.original_indices[i] < orig_count);
        if (scene.original_indices[i] != outlier0_idx)
            continue;
        ++sub_count;
        const PathTraceGpuTriangle& slot = scene.triangles[i];
        const Vec3f a{slot.a[0], slot.a[1], slot.a[2]};
        const Vec3f e1{slot.b[0], slot.b[1], slot.b[2]};
        const Vec3f e2{slot.c[0], slot.c[1], slot.c[2]};
        const Vec3f b = a + e1;
        const Vec3f c = a + e2;

        // Metadata preserved.
        REQUIRE_THAT(slot.c[3], Catch::Matchers::WithinAbs(0.4, 1e-6));
        REQUIRE_THAT(scene.shadings[i].albedo[0], Catch::Matchers::WithinAbs(0.8, 1e-6));
        REQUIRE_THAT(scene.shadings[i].albedo[3], Catch::Matchers::WithinAbs(0.4, 1e-6));

        // Winding and area.
        const Vec3f sub_cross = e1.cross(e2);
        const float sub_len = sub_cross.norm();
        REQUIRE(sub_len > 0.0f);
        REQUIRE_THAT((sub_cross / sub_len).dot(orig_unit_n), Catch::Matchers::WithinAbs(1.0, 1e-5));
        sub_area_sum += 0.5 * double(sub_len);

        // AABB shrinkage.
        const Vec3f smin = a.cwiseMin(b).cwiseMin(c);
        const Vec3f smax = a.cwiseMax(b).cwiseMax(c);
        const Vec3f sd = smax - smin;
        max_sub_half_area = std::max(max_sub_half_area, sd.x() * sd.y() + sd.y() * sd.z() + sd.z() * sd.x());

        // Smooth normals stay valid unit vectors lying within the parent's normal cone.
        REQUIRE(scene.normals[i][3] == 1u);
        for (size_t k = 0; k < 3; ++k) {
            const Vec3f vn = unpack_unit_vector_oct(scene.normals[i][k]);
            REQUIRE_THAT(vn.norm(), Catch::Matchers::WithinAbs(1.0, 1e-4));
            REQUIRE(vn.z() > 0.9f);
        }
    }

    REQUIRE(sub_count >= 2);
    REQUIRE_THAT(sub_area_sum, Catch::Matchers::WithinRel(orig_area, 1e-4));
    REQUIRE(max_sub_half_area < orig_half_area * 0.75f);

    // Flat outlier1 also split, while varying-normal smooth outlier stayed unsplit (count == 1).
    size_t sub1_count = 0;
    size_t varying_count = 0;
    for (uint32_t idx : scene.original_indices) {
        if (idx == outlier1_idx)
            ++sub1_count;
        if (idx == varying_smooth_idx)
            ++varying_count;
    }
    REQUIRE(sub1_count >= 2);
    REQUIRE(varying_count == 1);
}

TEST_CASE("Path tracer 5-step branchless GF(2) Pascal butterfly Sobol dimension 1 is bit-exact", "[PathTracer]")
{
    const auto bitfield_reverse = [](uint32_t x) -> uint32_t {
        x = ((x & 0x55555555u) << 1u) | ((x >> 1u) & 0x55555555u);
        x = ((x & 0x33333333u) << 2u) | ((x >> 2u) & 0x33333333u);
        x = ((x & 0x0F0F0F0Fu) << 4u) | ((x >> 4u) & 0x0F0F0F0Fu);
        x = ((x & 0x00FF00FFu) << 8u) | ((x >> 8u) & 0x00FF00FFu);
        return (x << 16u) | (x >> 16u);
    };

    const auto sobol_dim1_ref = [](uint32_t index) -> uint32_t {
        uint32_t result = 0u;
        uint32_t v = 0x80000000u;
        for (; index != 0u; index >>= 1u) {
            if ((index & 1u) != 0u)
                result ^= v;
            v ^= v >> 1u;
        }
        return result;
    };

    // Form A: butterfly after bitfieldReverse (left shifts).
    const auto sobol_dim1_post_rev = [&](uint32_t index) -> uint32_t {
        uint32_t x = bitfield_reverse(index);
        x ^= (x & 0x55555555u) << 1u;
        x ^= (x & 0x33333333u) << 2u;
        x ^= (x & 0x0F0F0F0Fu) << 4u;
        x ^= (x & 0x00FF00FFu) << 8u;
        x ^= (x & 0x0000FFFFu) << 16u;
        return x;
    };

    // Form B: butterfly before bitfieldReverse (right shifts).
    const auto sobol_dim1_pre_rev = [&](uint32_t index) -> uint32_t {
        uint32_t x = index;
        x ^= (x >> 1u) & 0x55555555u;
        x ^= (x >> 2u) & 0x33333333u;
        x ^= (x >> 4u) & 0x0F0F0F0Fu;
        x ^= (x >> 8u) & 0x00FF00FFu;
        x ^= (x >> 16u) & 0x0000FFFFu;
        return bitfield_reverse(x);
    };

    for (uint32_t i = 0u; i <= 65535u; ++i) {
        const uint32_t ref = sobol_dim1_ref(i);
        REQUIRE(sobol_dim1_post_rev(i) == ref);
        REQUIRE(sobol_dim1_pre_rev(i) == ref);
    }

    const std::array<uint32_t, 8> edge_indices = {
        0x00010000u, 0x00FFFFFFu, 0x55555555u, 0xAAAAAAAAu,
        0x7FFFFFFFu, 0x80000000u, 0xDEADBEEFu, 0xFFFFFFFFu
    };
    for (uint32_t idx : edge_indices) {
        const uint32_t ref = sobol_dim1_ref(idx);
        REQUIRE(sobol_dim1_post_rev(idx) == ref);
        REQUIRE(sobol_dim1_pre_rev(idx) == ref);
    }
}

TEST_CASE("Path tracer L2 spherical harmonics irradiance projection matches analytic sky and basis lobes", "[PathTracer]")
{
    constexpr int W = 128;
    constexpr int H = 64;
    const auto dir_from_uv = [](double u, double v) -> Vec3d {
        const double phi = (u - 0.5) * 2.0 * PI;
        const double theta = v * PI;
        const double sin_t = std::sin(theta);
        return Vec3d{sin_t * std::cos(phi), sin_t * std::sin(phi), std::cos(theta)};
    };
    const auto uv_from_dir = [](const Vec3d& dir) -> Vec2d {
        const double lon = (std::abs(dir.x()) + std::abs(dir.y()) > 1e-6) ? std::atan2(dir.y(), dir.x()) : 0.0;
        return Vec2d{lon * (0.5 / PI) + 0.5, std::acos(std::clamp(dir.z(), -1.0, 1.0)) / PI};
    };

    // Equirectangular u/v -> dir roundtrip matches pathtrace.comp:env_map_uv().
    for (int y = 0; y < H; y += 9) {
        for (int x = 0; x < W; x += 13) {
            const double u = (double(x) + 0.5) / double(W);
            const double v = (double(y) + 0.5) / double(H);
            const Vec3d d = dir_from_uv(u, v);
            REQUIRE_THAT(d.norm(), Catch::Matchers::WithinAbs(1.0, 1e-12));
            const Vec2d rt = uv_from_dir(d);
            REQUIRE_THAT(rt.x(), Catch::Matchers::WithinAbs(u, 1e-12));
            REQUIRE_THAT(rt.y(), Catch::Matchers::WithinAbs(v, 1e-12));
        }
    }

    const auto integrate_sh = [&](auto radiance_fn) -> std::array<Vec3f, 9> {
        std::array<Vec3d, 9> acc{};
        for (Vec3d& v : acc)
            v = Vec3d::Zero();
        const double d_phi = (2.0 * PI) / double(W);
        const double d_theta = PI / double(H);
        double total_omega = 0.0;
        for (int y = 0; y < H; ++y) {
            const double v = (double(y) + 0.5) / double(H);
            const double sin_t = std::sin(v * PI);
            const double row_omega = d_phi * d_theta * sin_t;
            total_omega += row_omega * double(W);
            for (int x = 0; x < W; ++x) {
                const double u = (double(x) + 0.5) / double(W);
                const Vec3d d = dir_from_uv(u, v);
                const Vec3d rad = radiance_fn(d) * row_omega;
                acc[0] += rad;
                acc[1] += rad * d.y();
                acc[2] += rad * d.z();
                acc[3] += rad * d.x();
                acc[4] += rad * (d.x() * d.y());
                acc[5] += rad * (d.y() * d.z());
                acc[6] += rad * (3.0 * d.z() * d.z() - 1.0);
                acc[7] += rad * (d.x() * d.z());
                acc[8] += rad * (d.x() * d.x() - d.y() * d.y());
            }
        }
        const double norm = (4.0 * PI) / total_omega;
        const std::array<double, 9> k = {
            1.0 / (4.0 * PI), 1.0 / (2.0 * PI), 1.0 / (2.0 * PI), 1.0 / (2.0 * PI),
            15.0 / (16.0 * PI), 15.0 / (16.0 * PI), 5.0 / (64.0 * PI),
            15.0 / (16.0 * PI), 15.0 / (64.0 * PI)
        };
        std::array<Vec3f, 9> sh{};
        for (size_t i = 0; i < 9; ++i)
            sh[i] = (acc[i] * (norm * k[i])).cast<float>();
        return sh;
    };

    const auto eval_sh = [](const std::array<Vec3f, 9>& sh, const Vec3f& n) -> Vec3f {
        const Vec3f v = sh[0]
            + sh[1] * n.y() + sh[2] * n.z() + sh[3] * n.x()
            + sh[4] * (n.x() * n.y()) + sh[5] * (n.y() * n.z())
            + sh[6] * (3.0f * n.z() * n.z() - 1.0f)
            + sh[7] * (n.x() * n.z()) + sh[8] * (n.x() * n.x() - n.y() * n.y());
        return v.cwiseMax(Vec3f::Zero());
    };

    // Constant L = 1 -> env_sh[0] = (1, 1, 1), all higher bands 0.
    const auto sh_const = integrate_sh([](const Vec3d&) { return Vec3d{1.0, 1.0, 1.0}; });
    REQUIRE_THAT(sh_const[0].x(), Catch::Matchers::WithinAbs(1.0, 1e-5));
    for (size_t i = 1; i < 9; ++i)
        REQUIRE_THAT(sh_const[i].x(), Catch::Matchers::WithinAbs(0.0, 1e-4));

    // Analytic sky dome L = 0.19 + 0.075 * z -> E(n)/pi = 0.19 + (2/3) * 0.075 * n.z.
    const auto sh_sky = integrate_sh([](const Vec3d& d) {
        const double v = 0.19 + 0.075 * d.z();
        return Vec3d{v, v, v};
    });
    REQUIRE_THAT(sh_sky[0].x(), Catch::Matchers::WithinAbs(0.19, 1e-4));
    REQUIRE_THAT(sh_sky[2].x(), Catch::Matchers::WithinAbs((2.0 / 3.0) * 0.075, 1e-4));
    const std::array<Vec3f, 4> test_normals = {
        Vec3f{0.0f, 0.0f, 1.0f},
        Vec3f{0.0f, 0.0f, -1.0f},
        Vec3f{1.0f, 0.0f, 0.0f},
        Vec3f(Vec3f{0.4f, -0.6f, 0.6928203f}.normalized())
    };
    for (const Vec3f& n : test_normals) {
        const float expected = 0.19f + (2.0f / 3.0f) * 0.075f * n.z();
        REQUIRE_THAT(eval_sh(sh_sky, n).x(), Catch::Matchers::WithinAbs(expected, 1e-4));
    }

    // L2 cosine-lobe attenuation A_2 / pi = 0.25 on every quadratic harmonic.
    const auto sh_xy = integrate_sh([](const Vec3d& d) { return Vec3d{d.x() * d.y(), 0.0, 0.0}; });
    REQUIRE_THAT(sh_xy[4].x(), Catch::Matchers::WithinAbs(0.25, 1e-3));
    const auto sh_z2 = integrate_sh([](const Vec3d& d) { return Vec3d{3.0 * d.z() * d.z() - 1.0, 0.0, 0.0}; });
    REQUIRE_THAT(sh_z2[6].x(), Catch::Matchers::WithinAbs(0.25, 1e-3));
    const auto sh_x2y2 = integrate_sh([](const Vec3d& d) { return Vec3d{d.x() * d.x() - d.y() * d.y(), 0.0, 0.0}; });
    REQUIRE_THAT(sh_x2y2[8].x(), Catch::Matchers::WithinAbs(0.25, 1e-3));
}

TEST_CASE("Path tracer tile time filter uses max on 2 samples, median on 3, and immediate bypass on overruns", "[PathTracer]")
{
    struct TestTileTimeFilter {
        std::array<float, 3> values{};
        size_t count{0};
        size_t next{0};
        float add(float ms, bool bypass_median = false)
        {
            if (bypass_median) {
                values.fill(ms);
                count = 1;
                next = 1;
                return ms;
            }
            values[next] = ms;
            next = (next + 1) % values.size();
            count = std::min(count + 1, values.size());
            if (count == 1)
                return values[0];
            if (count == 2)
                return std::max(values[0], values[1]);
            float a = values[0], b = values[1], c = values[2];
            if (a > b) std::swap(a, b);
            if (b > c) std::swap(b, c);
            if (a > b) std::swap(a, b);
            return b;
        }
        void clear() { count = next = 0; }
    };

    TestTileTimeFilter f;
    REQUIRE_THAT(f.add(0.10f), Catch::Matchers::WithinAbs(0.10, 1e-6));
    // Count == 2 returns max so a fast sky tile does not mask a dense toolpath tile.
    REQUIRE_THAT(f.add(0.80f), Catch::Matchers::WithinAbs(0.80, 1e-6));
    // Count == 3 returns median (rejects isolated single-frame spike).
    REQUIRE_THAT(f.add(0.12f), Catch::Matchers::WithinAbs(0.12, 1e-6));
    // Urgent >1.35x budget overrun bypasses median immediately.
    REQUIRE_THAT(f.add(1.50f, true), Catch::Matchers::WithinAbs(1.50, 1e-6));
    // Subsequent normal sample uses max(1.50, 0.30) until 3rd sample settles median.
    REQUIRE_THAT(f.add(0.30f), Catch::Matchers::WithinAbs(1.50, 1e-6));
    REQUIRE_THAT(f.add(0.28f), Catch::Matchers::WithinAbs(0.30, 1e-6));
    // Phase transition clear resets state cleanly.
    f.clear();
    REQUIRE_THAT(f.add(0.05f), Catch::Matchers::WithinAbs(0.05, 1e-6));
}
