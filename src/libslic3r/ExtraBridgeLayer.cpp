#include "ExtraBridgeLayer.hpp"

#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "ExPolygon.hpp"
#include "Polygon.hpp"
#include "Surface.hpp"
#include "libslic3r.h"

namespace Slic3r {

namespace {

// How far past a subject's box a clip polygon can still reach it: the safety offset, whose miter
// joins reach DefaultMiterLimit times its distance, plus SCALED_EPSILON and a little for rounding.
// SCALED_EPSILON alone is too little on large printers, whose coarser scaling makes it 10 units.
coord_t query_margin()
{
    return coord_t(std::ceil(DefaultMiterLimit * ClipperSafetyOffset + SCALED_EPSILON)) + 2;
}

// The polygons whose box overlaps `bbox`. A polygon farther away cannot change a Clipper
// result inside `bbox`, the safety offset included, as long as `bbox` is inflated by query_margin().
// The items are single rings, contours and holes alike: a hole's box lies inside its contour's,
// so a hole is never kept without its contour, and a far hole dropped changes nothing inside `bbox`.
template<class Items>
Items near_box(const Items &items, const std::vector<BoundingBox> &boxes, const BoundingBox &bbox)
{
    Items out;
    for (size_t i = 0; i < items.size(); ++i)
        if (boxes[i].overlap(bbox))
            out.emplace_back(items[i]);
    return out;
}

template<class Items>
std::vector<BoundingBox> boxes_of(const Items &items)
{
    std::vector<BoundingBox> out;
    out.reserve(items.size());
    for (const auto &item : items)
        out.emplace_back(get_extents(item));
    return out;
}

} // namespace

Surfaces split_second_bridge_layer(Surfaces &&surfaces_above, const Polygons &bridges_below, float offset_distance)
{
    Surfaces new_surfaces;
    new_surfaces.reserve(surfaces_above.size());

    // ORCA: Same-layer-top guard.
    //
    // Collect every stTop polygon present at layer i+1 (this region) and
    // expand it by the same `offset_distance` used by the bridge filter
    // below. Note that `offset_distance` here is the full wall-band
    // distance for the region (external wall width + all configured
    // internal wall widths, i.e. external + (wall_loops - 1) × internal),
    // not a single perimeter width. Any candidate second-bridge area that
    // falls under this expanded mask will be subtracted out below.
    //
    // Why this exists: detect_surfaces_type() classifies a layer's "top"
    // surfaces as the geometry that is not covered by the layer above. Those
    // stTop regions often have small stInternal islands embedded in them.
    // The pre-existing wall-band filter (shrink_ex/offset_ex by
    // offset_distance) is supposed to throw those tiny islands away, but
    // its result is sensitive to Clipper's floating-point order of
    // operations: on macOS ARM the filter eats them, on Windows/Intel it
    // doesn't. Visible bridges then show up scattered across the printed
    // top surface.
    //
    // Expanding stTop by offset_distance and subtracting it from the
    // overlap makes the decision platform-independent: an island fully
    // surrounded by stTop disappears regardless of which Clipper happens
    // to be doing the math, while large stInternal regions away from the
    // top survive intact (the expansion only nibbles the wall-band depth
    // inward).
    //
    // Keep ExPolygons throughout so that any holes inside an stTop surface
    // are offset with the correct sign (positive offset shrinks holes /
    // grows the solid region). Using Polygons + expand() would treat the
    // contour and each hole as independent polygons and could distort the
    // mask.
    // Kept as single rings (contours and holes, with their winding), so an island inside a large top
    // surface is clipped only with the holes near it, not with every hole of that surface.
    Polygons same_layer_top_expanded;
    {
        ExPolygons same_layer_top;
        for (const Surface &s : surfaces_above) {
            if (s.surface_type == stTop)
                same_layer_top.push_back(s.expolygon);
        }
        if (! same_layer_top.empty())
            same_layer_top_expanded = to_polygons(offset_ex(same_layer_top, offset_distance));
    }

    const std::vector<BoundingBox> bridge_boxes = boxes_of(bridges_below);
    const std::vector<BoundingBox> top_boxes    = boxes_of(same_layer_top_expanded);
    const coord_t                  margin       = query_margin();

    // For each surface in the layer above
    for (Surface &s_up : surfaces_above) {
        // Only reclassify stInternal polygons (i.e. what will become later solid and sparse infill)
        // Leave the rest unaffected
        if (s_up.surface_type != stInternal) {
            new_surfaces.push_back(std::move(s_up)); // do not modify them
            continue; // continue to the next surface
        }
        // Identify stInternal polygons that overlap with the bridging polygons on the layer underneath.
        Polygons p_up = to_polygons(s_up);
        ExPolygons overlap   = intersection_ex(p_up, near_box(bridges_below, bridge_boxes, get_extents(p_up).inflated(margin)), ApplySafetyOffset::Yes);
        // Filter out the resulting candidate bridges based on size. First perform a shrink operation...
        // ...followed by an expand operation to bring them back to the original size (positive offset)
        overlap = offset_ex(shrink_ex(overlap, offset_distance), offset_distance);

        // ORCA: subtract the expanded same-layer stTop mask (see comment above
        // the mask construction). Drops stInternal islands fully surrounded by
        // stTop at i+1 without affecting bridges that lie away from the top.
        if (! same_layer_top_expanded.empty() && ! overlap.empty())
            overlap = diff_ex(overlap, near_box(same_layer_top_expanded, top_boxes, get_extents(overlap).inflated(margin)), ApplySafetyOffset::Yes);

        // Now subtract the filtered new bridge layer from the remaining internal surfaces to create the new internal surface
        ExPolygons remainder = diff_ex(p_up, overlap, ApplySafetyOffset::Yes);

        // Remainder stays as stInternal
        ExPolygons unified_remainder = union_safety_offset_ex(remainder);
        for (auto &ex_remainder : unified_remainder) {
            Surface s(stInternal, ex_remainder);
            new_surfaces.push_back(std::move(s));
        }
        // Overlap portion becomes the new polygon type - stInternalAfterExternalBridge
        ExPolygons unified_overlap = union_safety_offset_ex(overlap);
        for (auto &ex_overlap : unified_overlap) {
            Surface s(stInternalAfterExternalBridge, ex_overlap);
            new_surfaces.push_back(std::move(s));
        }
    }
    return new_surfaces;
}

} // namespace Slic3r
