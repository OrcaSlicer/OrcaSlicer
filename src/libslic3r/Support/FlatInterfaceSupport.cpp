#include "FlatInterfaceSupport.hpp"

#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../ExPolygonCollection.hpp"
#include "../Print.hpp"
#include "../TriangleMesh.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <unordered_map>
#include <vector>

namespace Slic3r {

namespace {
    // Diagnostic trace, enabled with FLAT_INTERFACE_SPLIT_TRACE=1. Never changes behaviour.
    bool flat_trace_enabled()
    {
        static const bool enabled = std::getenv("FLAT_INTERFACE_SPLIT_TRACE") != nullptr;
        return enabled;
    }

    // A triangle qualifies as "horizontal underside" if its transformed normal is
    // pointing down and deviates from vertical by less than ~1 degree.
    // Tolerance rationale: float32 mesh coordinates contribute a normal error of
    // well below 0.01 degree for realistic model sizes, while the shallowest overhang
    // threshold of the slicer is an order of magnitude steeper, so no meaningful
    // sloped face can slip through, yet STL noise cannot split a flat face.
    constexpr double FLAT_NORMAL_Z   = -0.99984769515639; // -cos(1 degree)
    // Coplanarity tolerance when chaining triangles into one patch. float32
    // coordinates of a 2m model carry an absolute error of ~1.2e-4 mm, 1e-3 mm
    // gives an order of magnitude of head room while staying far below the
    // thinnest printable layer height (0.04 mm).
    constexpr double FLAT_Z_EPSILON  = 1e-3;
    // Minimum share of a connected component's area that must be covered by a
    // (set of) horizontal footprint(s) for the component to count as flat sourced.
    constexpr double FLAT_MIN_OVERLAP_RATIO = 0.5;

    struct PairHash {
        size_t operator()(const std::pair<int, int> &p) const {
            size_t h = std::hash<int>()(p.first);
            return h ^ (std::hash<int>()(p.second) + 0x9e3779b9 + (h << 6) + (h >> 2));
        }
    };
} // namespace

FlatContactPatches FlatContactPatches::collect(const PrintObject &object)
{
    FlatContactPatches out;
    const ModelObject *model_object = object.model_object();
    if (model_object == nullptr)
        return out;

    const Transform3d object_trafo = object.trafo_centered();

    // Faces of the current volume selected as horizontal undersides, by vertex index.
    std::vector<char>        face_flat;
    std::vector<double>      face_z;
    std::unordered_map<std::pair<int, int>, std::vector<int>, PairHash> edge_to_face;

    for (const ModelVolume *mv : model_object->volumes) {
        if (mv == nullptr || !mv->is_model_part())
            continue;
        const indexed_triangle_set &its = mv->mesh().its;
        if (its.indices.empty() || its.vertices.empty())
            continue;

        Transform3d trafo = object_trafo * mv->get_matrix();
        const bool  flip  = trafo.rotation().determinant() < 0.;
        // Cache transformed vertices of this volume.
        std::vector<Vec3d> pts(its.vertices.size());
        for (size_t i = 0; i < its.vertices.size(); ++ i)
            pts[i] = trafo * its.vertices[i].cast<double>();

        face_flat.assign(its.indices.size(), 0);
        face_z.assign(its.indices.size(), 0.);
        edge_to_face.clear();

        for (int face_idx = 0; face_idx < int(its.indices.size()); ++ face_idx) {
            const Vec3i32 &tri = its.indices[face_idx];
            const Vec3d &p0 = pts[flip ? tri[2] : tri[0]];
            const Vec3d &p1 = pts[flip ? tri[1] : tri[1]];
            const Vec3d &p2 = pts[flip ? tri[0] : tri[2]];
            Vec3d n = (p1 - p0).cross(p2 - p0);
            const double len = n.norm();
            if (len < EPSILON)
                continue; // degenerate
            n /= len;
            face_z[face_idx] = (p0.z() + p1.z() + p2.z()) / 3.;
            if (n.z() <= FLAT_NORMAL_Z)
                face_flat[face_idx] = 1;
            // Register edges of every face (also non flat ones, they may neighbor flat faces).
            for (int e = 0; e < 3; ++ e) {
                int a = tri[e], b = tri[(e + 1) % 3];
                if (a > b) std::swap(a, b);
                edge_to_face[{a, b}].emplace_back(face_idx);
            }
        }

        // Chain the horizontal faces into coplanar connected patches.
        std::vector<char> visited(its.indices.size(), 0);
        for (int seed = 0; seed < int(its.indices.size()); ++ seed) {
            if (!face_flat[seed] || visited[seed])
                continue;
            FlatContactPatch patch;
            double z_sum = 0.;
            int    z_cnt = 0;
            std::vector<int> queue{seed};
            visited[seed] = 1;
            while (!queue.empty()) {
                int f = queue.back();
                queue.pop_back();
                z_sum += face_z[f];
                ++ z_cnt;
                const Vec3i32 &tri = its.indices[f];
                for (int e = 0; e < 3; ++ e) {
                    int a = tri[e], b = tri[(e + 1) % 3];
                    if (a > b) std::swap(a, b);
                    auto it = edge_to_face.find({a, b});
                    if (it == edge_to_face.end())
                        continue;
                    for (int nf : it->second) {
                        if (nf == f || !face_flat[nf] || visited[nf])
                            continue;
                        if (std::abs(face_z[nf] - face_z[f]) > FLAT_Z_EPSILON)
                            continue;
                        visited[nf] = 1;
                        queue.push_back(nf);
                    }
                }
                // Project the triangle to the bed for the footprint outline.
                Polygon tri_poly;
                for (int v = 0; v < 3; ++ v) {
                    const Vec3d &p = pts[tri[v]];
                    tri_poly.points.emplace_back(scaled<coord_t>(p.x()), scaled<coord_t>(p.y()));
                }
                patch.footprint.emplace_back(std::move(tri_poly));
            }
            if (z_cnt > 0 && patch.footprint.size() >= 2) {
                patch.z        = z_sum / z_cnt;
                patch.footprint = union_(std::move(patch.footprint));
                patch.area     = area(patch.footprint);
                if (patch.area > 0.)
                    out.m_patches.emplace_back(std::move(patch));
            }
        }
    }

    // Stable order: by height, then by footprint position, so patch ids are deterministic.
    std::stable_sort(out.m_patches.begin(), out.m_patches.end(), [](const FlatContactPatch &a, const FlatContactPatch &b) {
        if (std::abs(a.z - b.z) > FLAT_Z_EPSILON)
            return a.z < b.z;
        const Point &pa = a.footprint.empty() ? Point() : a.footprint.front().points.front();
        const Point &pb = b.footprint.empty() ? Point() : b.footprint.front().points.front();
        if (pa.x() != pb.x())
            return pa.x() < pb.x();
        return pa.y() < pb.y();
    });

    if (flat_trace_enabled()) {
        std::fprintf(stderr, "FLATSPLIT patches=%zu\n", out.m_patches.size());
        for (size_t i = 0; i < out.m_patches.size(); ++ i)
            std::fprintf(stderr, "FLATSPLIT patch[%zu] z=%.4f area=%.2fmm2\n",
                i, out.m_patches[i].z, out.m_patches[i].area / (1000.0 * 1000.0));
    }

    return out;
}

Polygons FlatContactPatches::footprint_union(coordf_t z_low, coordf_t z_high) const
{
    Polygons mask;
    for (const FlatContactPatch &patch : m_patches)
        if (patch.z >= z_low && patch.z <= z_high)
            polygons_append(mask, patch.footprint);
    return mask.empty() ? Polygons() : union_(std::move(mask));
}

void FlatContactPatches::split_flat(const Polygons &src, coordf_t z_low, coordf_t z_high,
                                    Polygons *flat, Polygons *rest) const
{
    flat->clear();
    rest->clear();
    if (src.empty() || m_patches.empty())
        return;

    Polygons mask = this->footprint_union(z_low, z_high);
    if (mask.empty()) {
        *rest = src;
        if (flat_trace_enabled())
            std::fprintf(stderr, "FLATSPLIT split z=[%.3f,%.3f] src=%.2f no_mask\n", z_low, z_high, area(src) / 1e6);
        return;
    }
    ExPolygons components = union_ex(src);
    for (ExPolygon &comp : components) {
        const double comp_area = area(comp);
        if (comp_area <= 0.)
            continue;
        Polygons comp_polys = to_polygons(std::move(comp));
        Polygons inter      = intersection(comp_polys, mask);
        if (area(inter) >= FLAT_MIN_OVERLAP_RATIO * comp_area)
            polygons_append(*flat, std::move(comp_polys));
        else
            polygons_append(*rest, std::move(comp_polys));
    }
    if (flat_trace_enabled())
        std::fprintf(stderr, "FLATSPLIT split z=[%.3f,%.3f] src=%.2f flat=%.2f rest=%.2f comps=%zu\n",
            z_low, z_high, area(src) / 1e6, area(*flat) / 1e6, area(*rest) / 1e6, components.size());
}

void FlatContactPatches::attribute_per_patch(const Polygons &flat_src, coordf_t z_low, coordf_t z_high,
                                             std::vector<std::pair<size_t, Polygons>> *out,
                                             double margin_scaled) const
{
    out->clear();
    if (flat_src.empty() || m_patches.empty())
        return;

    // One physical contact plane may be tiled by several coplanar patches (a ring
    // assembled from several boxes, a face split by mesh segmentation, ...). A
    // connected contact component may therefore be covered by the union of several
    // patches rather than by one dominant patch. Split such a component between the
    // patches by footprint intersection and keep every covered piece, instead of
    // dropping the whole component because no single patch reaches the majority.
    ExPolygons components = union_ex(flat_src);
    for (ExPolygon &comp : components) {
        const double comp_area = area(comp);
        if (comp_area <= 0.)
            continue;
        Polygons comp_polys = to_polygons(std::move(comp));
        Polygons covered;
        std::vector<double> patch_areas(m_patches.size(), 0.);
        for (size_t pi = 0; pi < m_patches.size(); ++ pi) {
            const FlatContactPatch &patch = m_patches[pi];
            if (patch.z < z_low || patch.z > z_high || patch.footprint.empty())
                continue;
            Polygons inter = intersection(comp_polys, patch.footprint);
            if (! covered.empty())
                // Keep the attribution disjoint when coplanar footprints overlap.
                inter = diff(std::move(inter), covered);
            if (inter.empty())
                continue;
            patch_areas[pi] += area(inter);
            covered = covered.empty() ? inter : union_(std::move(covered), inter);
            bool merged = false;
            for (auto &entry : *out)
                if (entry.first == pi) {
                    polygons_append(entry.second, std::move(inter));
                    merged = true;
                    break;
                }
            if (! merged)
                out->emplace_back(pi, std::move(inter));
        }
        // The support margin around the contact (the generated contact polygons are
        // slightly larger than the model footprint) belongs to the same contact. Only
        // the strip within margin_scaled of the dominant footprint is attributed; a
        // neighbouring sloped overhang merging into this component stays further away
        // and therefore keeps the plain interface speed.
        if (margin_scaled > 0.) {
            size_t dominant = size_t(-1);
            double dominant_area = 0.;
            for (size_t pi = 0; pi < patch_areas.size(); ++ pi)
                if (patch_areas[pi] > dominant_area) { dominant_area = patch_areas[pi]; dominant = pi; }
            if (dominant != size_t(-1)) {
                Polygons remainder = covered.empty() ? comp_polys : diff(comp_polys, covered);
                if (! remainder.empty()) {
                    // "near" is an empty macro under the Windows headers, use another name.
                    Polygons near_strip = intersection(remainder, offset(m_patches[dominant].footprint, margin_scaled));
                    if (! near_strip.empty()) {
                        bool merged = false;
                        for (auto &entry : *out)
                            if (entry.first == dominant) {
                                entry.second = union_(std::move(entry.second), std::move(near_strip));
                                merged = true;
                                break;
                            }
                        if (! merged)
                            out->emplace_back(dominant, std::move(near_strip));
                    }
                }
            }
        }
    }
    out->erase(std::remove_if(out->begin(), out->end(), [](const std::pair<size_t, Polygons> &e) { return e.second.empty(); }), out->end());
}

bool top_interface_speed_split_active(const PrintObject &object)
{
    if (! object.config().support_top_interface_speed_split.value)
        return false;
    if (object.config().support_interface_top_layers.value <= 0)
        return false;

    // Resolve the effective speeds through the flow variant aware accessor. The
    // object config carries the merged values (preset + object overrides), the
    // print config resolves the active flow variant index. values[0] is never
    // read directly.
    const PrintConfig *print_config = object.print() != nullptr ? &object.print()->config() : nullptr;
    const size_t       flow_idx     = print_config != nullptr ? get_config_idx(*print_config, ConfigFlowDomain::Process, 0) : 0;
    auto resolved = [&object, print_config, flow_idx](const char *key) -> double {
        const ConfigOptionFloats *opt = object.config().option<ConfigOptionFloats>(key);
        if ((opt == nullptr || opt->size() <= flow_idx) && print_config != nullptr)
            opt = print_config->option<ConfigOptionFloats>(key);
        if (opt == nullptr || opt->size() <= flow_idx)
            return 0.;
        return opt->get_at(flow_idx);
    };
    const double interface_speed = resolved("support_interface_speed");
    if (interface_speed <= 0.)
        return false;
    const double top    = resolved("support_top_interface_top_speed");
    const double middle = resolved("support_top_interface_middle_speed");
    const double first  = resolved("support_top_interface_first_speed");
    // Equal speed short circuit: splitting into three equal speeds is a no-op.
    return ! (std::abs(top - interface_speed) < 0.01 &&
              std::abs(middle - interface_speed) < 0.01 &&
              std::abs(first - interface_speed) < 0.01);
}

} // namespace Slic3r