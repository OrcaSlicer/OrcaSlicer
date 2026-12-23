#include "CutBounded.hpp"

#include "ClipperUtils.hpp"
#include "CutUtils.hpp"
#include "ExPolygon.hpp"
#include "Geometry.hpp"
#include "Model.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "TriangleMesh.hpp"
#include "libslic3r.h"

#include <boost/log/trivial.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// A vertex closer to the cut plane than this (mm) lies on it. cut_mesh() puts the cap exactly at z = 0 in cut space, so
// this only has to absorb the float round trip through the part's own transformation.
constexpr double CAP_Z_TOL = 1e-3;
// A cap face is horizontal: its unit normal has |z| above this.
constexpr double CAP_NORMAL_Z = 0.99;
// Areas below this (mm^2) count as empty when comparing a cut face with the cut area.
constexpr double AREA_TOL_MM2 = 1e-4;

double area_of(const ExPolygons& expolys)
{
    double a = 0.;
    for (const ExPolygon& e : expolys)
        a += e.area();
    return a;
}

double area_tol_scaled(double reference_area_scaled)
{
    const double abs_tol = AREA_TOL_MM2 / (SCALING_FACTOR * SCALING_FACTOR);
    return std::max(abs_tol, 1e-6 * std::abs(reference_area_scaled));
}

Point to_scaled_point(const Vec2d& p) { return Point(coord_t(scale_(p.x())), coord_t(scale_(p.y()))); }

// The transformation from a part of the split object into cut space, where the cut plane is z = 0.
Transform3d to_cut_space(const ModelObject& object, int instance, const ModelVolume& volume, const Transform3d& cut_matrix)
{
    return cut_matrix.inverse() * object.instances[instance]->get_transformation().get_matrix_no_offset() * volume.get_matrix();
}

struct ShellCaps
{
    ExPolygons down; // caps closing the shell from below: the shell lies above the plane there
    ExPolygons up;   // caps closing the shell from above: the shell lies below the plane there
};

bool is_on_plane(const std::array<Vec3d, 3>& v)
{
    return std::all_of(v.begin(), v.end(), [](const Vec3d& p) { return std::abs(p.z()) <= CAP_Z_TOL; });
}

bool is_cap_triangle(const std::array<Vec3d, 3>& v, int& facing)
{
    if (!is_on_plane(v))
        return false;
    const Vec3d  n   = (v[1] - v[0]).cross(v[2] - v[0]);
    const double len = n.norm();
    if (len <= 0.)
        return false;
    const double nz = n.z() / len;
    if (nz < -CAP_NORMAL_Z)
        facing = -1;
    else if (nz > CAP_NORMAL_Z)
        facing = 1;
    else
        return false;
    return true;
}

ShellCaps shell_caps(const indexed_triangle_set& its, const Transform3d& trafo)
{
    // A mirroring transformation turns the faces inside out; their normals are flipped back here.
    const int flip = trafo.linear().determinant() < 0. ? -1 : 1;
    Polygons down, up;
    for (const stl_triangle_vertex_indices& f : its.indices) {
        std::array<Vec3d, 3> v;
        for (int i = 0; i < 3; ++i)
            v[i] = trafo * its.vertices[f[i]].cast<double>();
        int facing = 0;
        if (!is_cap_triangle(v, facing))
            continue;
        Polygon tri({ to_scaled_point(v[0].head<2>()), to_scaled_point(v[1].head<2>()), to_scaled_point(v[2].head<2>()) });
        if (std::abs(tri.area()) <= 0.)
            continue;
        if (tri.area() < 0.)
            tri.reverse();
        (facing * flip < 0 ? down : up).emplace_back(std::move(tri));
    }
    ShellCaps caps;
    if (!down.empty())
        caps.down = union_ex(down);
    if (!up.empty())
        caps.up = union_ex(up);
    return caps;
}

// Which side of the plane a part lies on: true above. Parts touching the plane only at their cap are decided by
// the first vertex clearly off it, as the Cut gizmo's part selection does.
bool part_is_above(const indexed_triangle_set& its, const Transform3d& trafo)
{
    for (const Vec3f& v : its.vertices) {
        const double z = (trafo * v.cast<double>()).z();
        if (std::abs(z) > CAP_Z_TOL)
            return z > 0.;
    }
    return true;
}

struct UnionFind
{
    std::vector<size_t> parent;
    explicit UnionFind(size_t n) : parent(n) { std::iota(parent.begin(), parent.end(), size_t(0)); }
    size_t find(size_t i)
    {
        while (parent[i] != i) {
            parent[i] = parent[parent[i]];
            i         = parent[i];
        }
        return i;
    }
    void unite(size_t a, size_t b)
    {
        a = find(a);
        b = find(b);
        if (a != b)
            parent[std::max(a, b)] = std::min(a, b);
    }
};

bool overlaps(const ExPolygon& a, const ExPolygon& b)
{
    if (!get_extents(a).overlap(get_extents(b)))
        return false;
    const ExPolygons common = intersection_ex(a, b);
    return area_of(common) > area_tol_scaled(std::min(a.area(), b.area()));
}

} // namespace

Polygon cut_rect_polygon(const CutRect& rect)
{
    return Polygon({ to_scaled_point(rect.min), to_scaled_point(Vec2d(rect.max.x(), rect.min.y())), to_scaled_point(rect.max),
                     to_scaled_point(Vec2d(rect.min.x(), rect.max.y())) });
}

CapClass classify_cap(const ExPolygon& cap, const Polygon& rect)
{
    const double cap_area = cap.area();
    const double tol      = area_tol_scaled(cap_area);
    const Polygons clip{ rect };
    if (area_of(diff_ex(cap, clip)) <= tol)
        return CapClass::Inside;
    if (area_of(intersection_ex(cap, clip)) <= tol)
        return CapClass::Outside;
    return CapClass::Straddling;
}

int BoundedCutPlan::inside_contour_at(const Vec2d& pt) const
{
    const Point p      = to_scaled_point(pt);
    int         inside = 0;
    for (const Contour& c : contours) {
        if (c.cls != CapClass::Inside)
            continue;
        if (c.shape.contains(p))
            return inside;
        ++inside;
    }
    return -1;
}

int BoundedCutPlan::contour_at(const Vec2d& pt) const
{
    const Point p = to_scaled_point(pt);
    for (size_t i = 0; i < contours.size(); ++i)
        if (contours[i].shape.contains(p))
            return int(i);
    return -1;
}

void BoundedCutPlan::set_selection(std::vector<bool> upper)
{
    if (upper.size() != parts.size())
        return;
    for (const std::vector<size_t>& group : weld_groups)
        for (size_t member : group)
            upper[member] = upper[group.front()];

    bool has_upper = false, has_lower = false;
    for (size_t i = 0; i < parts.size(); ++i) {
        parts[i].selected = upper[i];
        if (!parts[i].is_modifier)
            (upper[i] ? has_upper : has_lower) = true;
    }

    contour_flipped.clear();
    bool any_cut = false;
    for (Contour& c : contours) {
        if (c.cls == CapClass::Outside)
            continue;
        const bool above_upper = !c.above.empty() && upper[c.above.front()];
        if (!c.above.empty() &&
            std::any_of(c.below.begin(), c.below.end(), [&upper, above_upper](size_t b) { return upper[b] != above_upper; }))
            any_cut = true;
        if (c.cls == CapClass::Inside) {
            c.flipped = !c.above.empty() && !above_upper;
            contour_flipped.push_back(c.flipped);
        }
    }
    separates = any_cut && has_upper && has_lower;
}

bool BoundedCutPlan::any_flipped() const
{
    return std::any_of(contour_flipped.begin(), contour_flipped.end(), [](bool f) { return f; });
}

ModelObject* make_bounded_split_object(Model& out, const ModelObject& object, int instance, const Transform3d& cut_matrix)
{
    out.clear_objects();
    {
        Cut cut(&object, instance, cut_matrix);
        const ModelObjectPtrs& res = cut.perform_with_plane();
        if (res.empty())
            return nullptr;
        out.add_object(*res.front());
    }
    ModelObject*           split   = out.objects.front();
    const ModelVolumePtrs& volumes = split->volumes;
    for (int id = int(volumes.size()) - 1; id >= 0; --id)
        if (volumes[id]->is_splittable())
            volumes[id]->split(1, false); // paint is remapped by the contour cut afterwards
    return split;
}

BoundedCutPlan plan_bounded_cut(const ModelObject& split_object, int instance, const Transform3d& cut_matrix, const CutRect& rect)
{
    BoundedCutPlan plan;
    const ModelVolumePtrs& volumes = split_object.volumes;
    const size_t           n       = volumes.size();

    // 1. Caps and plane side of every shell.
    std::vector<ShellCaps> caps(n);
    std::vector<bool>      above(n, true);
    plan.parts.resize(n);
    for (size_t i = 0; i < n; ++i) {
        const ModelVolume& vol   = *volumes[i];
        const Transform3d  trafo = to_cut_space(split_object, instance, vol, cut_matrix);
        above[i]                 = part_is_above(vol.mesh().its, trafo);
        plan.parts[i]            = Cut::Part{ above[i], !vol.is_model_part() };
        if (vol.is_model_part())
            caps[i] = shell_caps(vol.mesh().its, trafo);
    }

    // 2. Cut faces: every down cap paired with the up caps it overlaps (a face seen from both of its sides).
    struct CapRef { size_t shell; size_t idx; bool down; };
    std::vector<CapRef> refs;
    for (size_t i = 0; i < n; ++i) {
        for (size_t k = 0; k < caps[i].down.size(); ++k)
            refs.push_back({ i, k, true });
        for (size_t k = 0; k < caps[i].up.size(); ++k)
            refs.push_back({ i, k, false });
    }
    auto shape_of = [&caps](const CapRef& r) -> const ExPolygon& { return r.down ? caps[r.shell].down[r.idx] : caps[r.shell].up[r.idx]; };

    UnionFind cap_uf(refs.size());
    for (size_t a = 0; a < refs.size(); ++a)
        for (size_t b = a + 1; b < refs.size(); ++b)
            if (refs[a].down != refs[b].down && overlaps(shape_of(refs[a]), shape_of(refs[b])))
                cap_uf.unite(a, b);

    std::unordered_map<size_t, size_t> root_to_contour;
    std::vector<ExPolygons>            contour_shapes;
    for (size_t a = 0; a < refs.size(); ++a) {
        const size_t root = cap_uf.find(a);
        auto         it   = root_to_contour.find(root);
        if (it == root_to_contour.end()) {
            it = root_to_contour.emplace(root, plan.contours.size()).first;
            plan.contours.emplace_back();
            contour_shapes.emplace_back();
        }
        BoundedCutPlan::Contour& c = plan.contours[it->second];
        contour_shapes[it->second].push_back(shape_of(refs[a]));
        std::vector<size_t>& side = refs[a].down ? c.above : c.below;
        if (std::find(side.begin(), side.end(), refs[a].shell) == side.end())
            side.push_back(refs[a].shell);
    }

    // 3. Classify each face against the cut area.
    const Polygon rect_poly = cut_rect_polygon(rect);
    for (size_t ci = 0; ci < plan.contours.size(); ++ci) {
        BoundedCutPlan::Contour& c      = plan.contours[ci];
        ExPolygons               merged = union_ex(contour_shapes[ci]);
        // Overlapping parts can leave one face as several pieces; the largest one stands for it.
        std::sort(merged.begin(), merged.end(), [](const ExPolygon& l, const ExPolygon& r) { return l.area() > r.area(); });
        c.shape = merged.empty() ? ExPolygon() : merged.front();
        bool all_inside = true, all_outside = true;
        for (const ExPolygon& piece : merged) {
            const CapClass cls = classify_cap(piece, rect_poly);
            all_inside &= cls == CapClass::Inside;
            all_outside &= cls == CapClass::Outside;
        }
        c.cls = all_inside ? CapClass::Inside : all_outside ? CapClass::Outside : CapClass::Straddling;
        if (c.cls == CapClass::Straddling)
            plan.has_straddling = true;
    }

    // 4. Shells meeting at an Outside face become one piece again.
    UnionFind shell_uf(n);
    for (const BoundedCutPlan::Contour& c : plan.contours) {
        if (c.cls != CapClass::Outside)
            continue;
        std::vector<size_t> all = c.above;
        all.insert(all.end(), c.below.begin(), c.below.end());
        for (size_t k = 1; k < all.size(); ++k)
            shell_uf.unite(all.front(), all[k]);
    }

    // 5. Two-colour the joined pieces across the faces that stay cut: the piece above a face goes to the upper object,
    //    the piece below it to the lower one. A piece found on both sides of a cut means nothing is separated.
    //    Straddling faces take part as if they were cut, so the preview stays stable while the area is resized.
    std::vector<std::vector<std::pair<size_t, int>>> adj(n); // (other group, parity: 1 = opposite side, 0 = same side)
    auto add_constraint = [&adj](size_t a, size_t b, int parity) {
        adj[a].emplace_back(b, parity);
        adj[b].emplace_back(a, parity);
    };
    bool conflict = false;
    bool any_cut  = false;
    for (const BoundedCutPlan::Contour& c : plan.contours) {
        if (c.cls == CapClass::Outside || c.above.empty() || c.below.empty())
            continue;
        any_cut         = true;
        const size_t a0 = shell_uf.find(c.above.front());
        for (size_t a : c.above)
            add_constraint(a0, shell_uf.find(a), 0);
        for (size_t b : c.below) {
            const size_t gb = shell_uf.find(b);
            if (gb == a0)
                conflict = true;
            add_constraint(a0, gb, 1);
        }
    }

    // Material of each joined piece above and below the plane, used to settle ties and pieces that touch no cut face.
    std::vector<double> volume_up(n, 0.), volume_down(n, 0.);
    for (size_t i = 0; i < n; ++i)
        if (volumes[i]->is_model_part()) {
            const double v = std::abs(double(its_volume(volumes[i]->mesh().its)));
            (above[i] ? volume_up : volume_down)[shell_uf.find(i)] += v;
        }

    std::vector<int> color(n, -1); // 1 = upper
    for (size_t g = 0; g < n; ++g) {
        if (shell_uf.find(g) != g || color[g] != -1 || adj[g].empty())
            continue;
        std::vector<size_t> component{ g };
        color[g] = 1;
        for (size_t qi = 0; qi < component.size(); ++qi) {
            const size_t cur = component[qi];
            for (const auto& [other, parity] : adj[cur]) {
                const int want = color[cur] ^ parity;
                if (color[other] == -1) {
                    color[other] = want;
                    component.push_back(other);
                } else if (color[other] != want)
                    conflict = true;
            }
        }
        // Keep the orientation that agrees with the plane for most faces of this piece.
        size_t agree = 0, disagree = 0;
        for (const BoundedCutPlan::Contour& c : plan.contours)
            if (c.cls != CapClass::Outside && !c.above.empty() && !c.below.empty()) {
                const size_t ga = shell_uf.find(c.above.front());
                if (std::find(component.begin(), component.end(), ga) != component.end())
                    (color[ga] == 1 ? agree : disagree) += 1;
            }
        // On a tie, keep the orientation that leaves more material on its own side of the plane.
        bool flip = disagree > agree;
        if (disagree == agree) {
            double kept = 0., swapped = 0.;
            for (size_t cg : component) {
                kept    += color[cg] == 1 ? volume_up[cg] : volume_down[cg];
                swapped += color[cg] == 1 ? volume_down[cg] : volume_up[cg];
            }
            flip = swapped > kept;
        }
        if (flip)
            for (size_t cg : component)
                color[cg] ^= 1;
    }

    // Groups touching no cut face keep the side of the plane most of their material lies on.
    for (size_t g = 0; g < n; ++g)
        if (shell_uf.find(g) == g && color[g] == -1)
            color[g] = volume_up[g] >= volume_down[g] ? 1 : 0;

    bool has_upper = false, has_lower = false;
    for (size_t i = 0; i < n; ++i) {
        if (!volumes[i]->is_model_part())
            continue;
        const bool upper       = color[shell_uf.find(i)] == 1;
        plan.parts[i].selected = upper;
        (upper ? has_upper : has_lower) = true;
    }

    // 6. Per-face results for connectors and the weld.
    for (BoundedCutPlan::Contour& c : plan.contours) {
        if (c.cls != CapClass::Inside)
            continue;
        c.flipped = !c.above.empty() && color[shell_uf.find(c.above.front())] != 1;
        plan.inside_caps_2d.push_back({ c.shape });
        plan.contour_flipped.push_back(c.flipped);
    }

    std::unordered_map<size_t, std::vector<size_t>> groups;
    for (size_t i = 0; i < n; ++i)
        if (volumes[i]->is_model_part())
            groups[shell_uf.find(i)].push_back(i);
    for (auto& [root, members] : groups)
        if (members.size() > 1)
            plan.weld_groups.push_back(members);
    std::sort(plan.weld_groups.begin(), plan.weld_groups.end());

    plan.separates = any_cut && !conflict && has_upper && has_lower;
    return plan;
}

void its_weld_vertices(indexed_triangle_set& its, double tol)
{
    if (its.vertices.empty())
        return;
    const double cell = std::max(tol, 1e-9);
    auto key_of = [cell](const Vec3d& p, int dx, int dy, int dz) {
        const int64_t x = int64_t(std::floor(p.x() / cell)) + dx;
        const int64_t y = int64_t(std::floor(p.y() / cell)) + dy;
        const int64_t z = int64_t(std::floor(p.z() / cell)) + dz;
        return uint64_t((x * 73856093) ^ (y * 19349663) ^ (z * 83492791));
    };

    std::unordered_map<uint64_t, std::vector<int>> grid;
    std::vector<int>   remap(its.vertices.size(), -1);
    std::vector<Vec3f> kept;
    kept.reserve(its.vertices.size());
    const double tol2 = tol * tol;
    for (size_t vi = 0; vi < its.vertices.size(); ++vi) {
        const Vec3d p     = its.vertices[vi].cast<double>();
        int         found = -1;
        for (int dx = -1; dx <= 1 && found < 0; ++dx)
            for (int dy = -1; dy <= 1 && found < 0; ++dy)
                for (int dz = -1; dz <= 1 && found < 0; ++dz) {
                    auto it = grid.find(key_of(p, dx, dy, dz));
                    if (it == grid.end())
                        continue;
                    for (int cand : it->second)
                        if ((kept[cand].cast<double>() - p).squaredNorm() <= tol2) {
                            found = cand;
                            break;
                        }
                }
        if (found < 0) {
            found = int(kept.size());
            kept.push_back(its.vertices[vi]);
            grid[key_of(p, 0, 0, 0)].push_back(found);
        }
        remap[vi] = found;
    }

    std::vector<stl_triangle_vertex_indices> faces;
    faces.reserve(its.indices.size());
    for (const stl_triangle_vertex_indices& f : its.indices) {
        const stl_triangle_vertex_indices g(remap[f[0]], remap[f[1]], remap[f[2]]);
        if (g[0] != g[1] && g[1] != g[2] && g[0] != g[2])
            faces.push_back(g);
    }
    its.vertices = std::move(kept);
    its.indices  = std::move(faces);
    its_compactify_vertices(its);
}

size_t weld_rejoined_shells(ModelObject& object, const BoundedCutPlan& plan, int instance, const Transform3d& cut_matrix, double weld_tol)
{
    size_t                 fallbacks = 0;
    const ModelVolumePtrs& volumes   = object.volumes;

    for (const std::vector<size_t>& group : plan.weld_groups) {
        // Only parts with the same settings can share a mesh; overlapping parts of different settings stay apart.
        std::vector<std::vector<size_t>> buckets;
        for (size_t s : group) {
            if (s >= volumes.size() || !volumes[s]->is_model_part())
                continue;
            auto same = std::find_if(buckets.begin(), buckets.end(), [&](const std::vector<size_t>& b) {
                const ModelVolume& r = *volumes[b.front()];
                const ModelVolume& v = *volumes[s];
                return r.extruder_id() == v.extruder_id() && r.material_id() == v.material_id() && r.config.get().equals(v.config.get());
            });
            if (same == buckets.end())
                buckets.push_back({ s });
            else
                same->push_back(s);
        }

        for (const std::vector<size_t>& bucket : buckets) {
            if (bucket.size() < 2)
                continue;

            indexed_triangle_set welded;
            size_t               open_before = 0;
            for (size_t s : bucket) {
                const ModelVolume&          vol   = *volumes[s];
                const Transform3d           trafo = to_cut_space(object, instance, vol, cut_matrix);
                const indexed_triangle_set& src   = vol.mesh().its;
                open_before += its_num_open_edges(src);

                // A cap is removed only where a shell on its other side is welded in as well.
                ExPolygons removable;
                for (const BoundedCutPlan::Contour& c : plan.contours) {
                    if (c.cls != CapClass::Outside)
                        continue;
                    const bool is_above = std::find(c.above.begin(), c.above.end(), s) != c.above.end();
                    const bool is_below = std::find(c.below.begin(), c.below.end(), s) != c.below.end();
                    if (!is_above && !is_below)
                        continue;
                    const std::vector<size_t>& other = is_above ? c.below : c.above;
                    if (std::any_of(other.begin(), other.end(),
                                    [&bucket](size_t o) { return std::find(bucket.begin(), bucket.end(), o) != bucket.end(); }))
                        removable.push_back(c.shape);
                }
                removable = offset_ex(removable, float(scale_(0.01)));
                const BoundingBox removable_bb = get_extents(removable);

                indexed_triangle_set part;
                part.vertices.reserve(src.vertices.size());
                for (const Vec3f& v : src.vertices)
                    part.vertices.emplace_back((trafo * v.cast<double>()).cast<float>());
                part.indices.reserve(src.indices.size());
                const bool left_handed = trafo.linear().determinant() < 0.;
                for (stl_triangle_vertex_indices f : src.indices) {
                    if (left_handed)
                        std::swap(f[1], f[2]);
                    std::array<Vec3d, 3> v{ part.vertices[f[0]].cast<double>(), part.vertices[f[1]].cast<double>(),
                                            part.vertices[f[2]].cast<double>() };
                    // Every face lying in the plane over a removed cap goes, also the zero area ones the cap
                    // triangulation leaves along a straight run of edge vertices, which have no normal to test.
                    if (!removable.empty() && is_on_plane(v)) {
                        const Point c = to_scaled_point(((v[0] + v[1] + v[2]) / 3.).head<2>());
                        if (removable_bb.contains(c) &&
                            std::any_of(removable.begin(), removable.end(), [&c](const ExPolygon& e) { return e.contains(c); }))
                            continue;
                    }
                    part.indices.push_back(f);
                }
                its_merge(welded, part);
            }

            its_weld_vertices(welded, weld_tol);
            const size_t open_after = its_num_open_edges(welded);
            if (welded.indices.empty() || open_after > open_before) {
                ++fallbacks;
                BOOST_LOG_TRIVIAL(warning) << "Bounded cut: the weld of " << bucket.size() << " rejoined shells left " << open_after
                                           << " open edges (" << open_before << " before), keeping the shells as they were";
                continue;
            }

            ModelVolume&      first = *volumes[bucket.front()];
            const Transform3d back  = to_cut_space(object, instance, first, cut_matrix).inverse();
            TriangleMesh      mesh(welded);
            mesh.transform(back, true);
            first.set_mesh(std::move(mesh));
            first.calculate_convex_hull();
            first.invalidate_convex_hull_2d();
            first.set_new_unique_id();
            for (size_t k = 1; k < bucket.size(); ++k)
                volumes[bucket[k]]->set_mesh(TriangleMesh());
        }
    }
    return fallbacks;
}

} // namespace Slic3r
