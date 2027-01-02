// Independent exact check of a finished shape-aware layout, rebuilt from the ArrangePolygons alone.

#include "Engine.hpp"
#include "Exact.hpp"
#include "Scene.hpp"

#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/ShapeAwareArrange.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cstddef>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r { namespace arrangement { namespace shape_aware {

using namespace detail;

namespace {

struct Placed
{
    const ArrangePolygon *ap = nullptr;
    PlacedGeometry        g;
};

Placed at_pose(const ArrangePolygon &ap) { return {&ap, placed_geometry(ap)}; }

std::string name(const ArrangePolygon &ap, size_t i) { return ap.name.empty() ? "item " + std::to_string(i) : ap.name; }

bool hulls_overlap(const Placed &a, const Placed &b)
{
    if (!get_extents(a.g.hull).overlap(get_extents(b.g.hull)))
        return false;
    return !intersection(Polygons{a.g.hull}, offset(b.g.hull, -float(certify_tolerance()))).empty();
}

// Real objects must keep apart by the sum of their inflations: no overlap, and outlines that far
// apart. Objects with supports or a raft, and objects next to them, keep their grown hulls apart.
bool too_close(const Placed &a, const Placed &b)
{
    if (a.ap->has_support || b.ap->has_support)
        return hulls_overlap(a, b);
    if (!a.g.bb.overlap(b.g.bb))
        return false;
    if (!intersection_ex(a.g.shape, offset_ex(b.g.shape, -float(certify_tolerance()))).empty())
        return true;
    const double need = double(a.g.inflation + b.g.inflation) - double(spacing_tolerance());
    return need > 0. && outline_distance(a.g.shape, b.g.shape, need) < need;
}

bool real_object(const ArrangePolygon &ap) { return !ap.is_virt_object && !ap.is_bed_exclusion; }

} // namespace

std::vector<std::string> verify(const ArrangePolygons &items, const ArrangePolygons &fixed, const BedShape &shape,
                                const ArrangeParams &params, bool shrink_deferred)
{
    std::vector<std::string> out;
    const std::optional<BedGeom> bed = bed_geom(shape, params, shrink_deferred);
    if (!bed) {
        out.emplace_back("the bed is infinite or has no room left");
        return out;
    }
    std::vector<Placed> placed(items.size());
    for (size_t i = 0; i < items.size(); ++i)
        if (items[i].bed_idx >= 0 && !item_shape(items[i]).empty())
            placed[i] = at_pose(items[i]);

    std::vector<Placed> fixed_placed;
    for (const ArrangePolygon &f : fixed)
        if (f.bed_idx >= 0 && !item_shape(f).empty())
            fixed_placed.push_back(at_pose(f));
    // Exclusion regions apply on every plate, as keep-out areas.
    std::vector<ArrangePolygon> every_plate(params.excluded_regions.begin(), params.excluded_regions.end());
    std::vector<Placed>         every_placed;
    for (ArrangePolygon &r : every_plate) {
        r.is_virt_object = true;
        if (!item_shape(r).empty())
            every_placed.push_back(at_pose(r));
    }

    // What shares each plate by material, the real objects staying there first: a plate they are left
    // alone on counts too.
    std::map<int, std::vector<const ArrangePolygon *>> by_plate;
    for (const Placed &f : fixed_placed)
        if (real_object(*f.ap))
            by_plate[f.ap->bed_idx].push_back(f.ap);
    for (size_t i = 0; i < items.size(); ++i) {
        const Placed &p = placed[i];
        if (!p.ap)
            continue;
        const ArrangePolygon &ap = items[i];
        by_plate[ap.bed_idx].push_back(&ap);
        if (!bed->contains(p.g.hull))
            out.push_back(name(ap, i) + " leaves the bed");
        auto check_fixed = [&](const Placed &f) {
            const ArrangePolygon &fa = *f.ap;
            if (!real_object(fa)) {
                // Calibration regions are given up only when nothing else fits; not a violation.
                if (fa.is_extrusion_cali_object)
                    return;
                if (fa.is_bed_exclusion && !bed_exclusion_applies(ap, fa))
                    return;
                if (overlaps(p.g.hull, certify_shrunk(f.g.dil), f.g.bb))
                    out.push_back(name(ap, i) + " overlaps " + (fa.name.empty() ? std::string("a keep-out area") : fa.name));
                if (fa.is_wipe_tower && params.compacted_tower_growth >= 0 && ap.height > params.clearance_height_to_rod) {
                    const BoundingBox raw = get_extents(f.g.shape);
                    const coord_t     y1 = raw.min.y() + params.compacted_tower_growth, y2 = raw.max.y() - params.compacted_tower_growth;
                    const coord_t     clr = scaled(params.clearance_dist_to_rod);
                    if (!(p.g.raw_bb.max.y() <= y1 - clr || p.g.raw_bb.min.y() >= y2 + clr))
                        out.push_back(name(ap, i) + " is in the Y span of a compacted prime tower");
                }
            } else if (too_close(p, f))
                out.push_back(name(ap, i) + " is too close to fixed " + (fa.name.empty() ? std::string("object") : fa.name));
        };
        for (const Placed &f : fixed_placed)
            if (f.ap->bed_idx == ap.bed_idx)
                check_fixed(f);
        for (const Placed &f : every_placed)
            check_fixed(f);
        for (size_t j = i + 1; j < items.size(); ++j)
            if (placed[j].ap && items[j].bed_idx == ap.bed_idx && too_close(p, placed[j]))
                out.push_back(name(ap, i) + " is too close to " + name(items[j], j));
    }
    for (const auto &[plate, on] : by_plate)
        if (!materials_valid(on, params.allow_multi_materials_on_same_plate))
            out.push_back("plate " + std::to_string(plate + 1) + " mixes materials that may not share it");
    return out;
}

std::vector<std::string> verify(const ArrangePolygons &items, const ArrangePolygons &fixed, const Points &bed, const ArrangeParams &params,
                                bool shrink_deferred)
{
    return verify(items, fixed, classify_bed(bed), params, shrink_deferred);
}

}}} // namespace Slic3r::arrangement::shape_aware
