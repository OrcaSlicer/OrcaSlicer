#include "../ClipperUtils.hpp"
#include "../Layer.hpp"
#include "../Polyline.hpp"
#include "libslic3r/Surface.hpp"
#include <algorithm>
#include <vector>
#include "libslic3r/AABBTreeIndirect.hpp"
#include <cstddef>
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/libslic3r.h"
#include <cassert>
#include "libslic3r/Polygon.hpp"

#include "RetractWhenCrossingPerimeters.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/SurfaceCollection.hpp"

namespace Slic3r {

bool RetractWhenCrossingPerimeters::travel_inside_internal_regions(const Layer &layer, const Polyline &travel)
{
    if (m_layer != &layer) {
        // Update cache.
        m_layer = &layer;
        m_internal_islands.clear();
        m_aabbtree_internal_islands.clear();
        // Collect expolygons of internal slices.
        for (const LayerRegion *layerm : layer.regions())
            for (const Surface &surface : layerm->get_slices().surfaces)
                if (surface.is_internal())
                    m_internal_islands.emplace_back(&surface.expolygon);
        // Calculate bounding boxes of internal slices.
        std::vector<AABBTreeIndirect::BoundingBoxWrapper> bboxes;
        bboxes.reserve(m_internal_islands.size());
        for (size_t i = 0; i < m_internal_islands.size(); ++ i)
            bboxes.emplace_back(i, get_extents(*m_internal_islands[i]));
        // Build AABB tree over bounding boxes of internal slices.
        m_aabbtree_internal_islands.build_modify_input(bboxes);
    }

    BoundingBox           bbox_travel = get_extents(travel);
    AABBTree::BoundingBox bbox_travel_eigen{ bbox_travel.min, bbox_travel.max };
    int result = -1;
    bbox_travel.offset(SCALED_EPSILON);
    AABBTreeIndirect::traverse(m_aabbtree_internal_islands, 
        [&bbox_travel_eigen](const AABBTree::Node &node) {
            return bbox_travel_eigen.intersects(node.bbox);
        },
        [&travel, &bbox_travel, &result, &islands = m_internal_islands](const AABBTree::Node &node) {
            assert(node.is_leaf());
            assert(node.is_valid());
            Polygons clipped = ClipperUtils::clip_clipper_polygons_with_subject_bbox(*islands[node.idx], bbox_travel);
            if (diff_pl(travel, clipped).empty()) {
                // Travel path is completely inside an "internal" island. Don't retract.
                result = int(node.idx);
                // Stop traversal.
                return false;
            }
            // Continue traversal.
            return true;
        });
    return result != -1;
}

bool RetractWhenCrossingPerimeters::travel_inside_support_islands(const SupportLayer &layer, const Polyline &travel)
{
    if (m_support_layer != &layer) {
        m_support_layer = &layer;
        m_support_islands.clear();
        const auto collect = [this](const ExPolygons &islands) {
            for (const ExPolygon &island : islands) {
                SupportIsland &added = m_support_islands.emplace_back();
                added.expolygon = &island;
                added.box       = get_extents(island).inflated(SCALED_EPSILON);
                added.holes.reserve(island.holes.size());
                for (const Polygon &hole : island.holes)
                    added.holes.emplace_back(get_extents(hole));
            }
        };
        collect(layer.support_islands);
        if (layer.support_type == stInnerTree)
            collect(layer.base_areas);
    }

    const BoundingBox box    = get_extents(travel);
    const BoundingBox around = box.inflated(SCALED_EPSILON);
    return std::any_of(m_support_islands.begin(), m_support_islands.end(), [&](const SupportIsland &island) {
        // A travel that leaves the box of the contour leaves the island.
        if (! island.box.contains(box))
            return false;
        // The outlines cut at the box of the travel, as ExPolygon::contains() cuts them: nothing would be left of a
        // hole away from it.
        Polygons near_travel {
            ClipperUtils::clip_clipper_polygon_with_subject_bbox(island.expolygon->contour, around) };
        for (size_t i = 0; i < island.holes.size(); ++ i)
            if (island.holes[i].overlap(around))
                near_travel.emplace_back(
                    ClipperUtils::clip_clipper_polygon_with_subject_bbox(island.expolygon->holes[i], around));
        return diff_pl(travel, near_travel).empty();
    });
}

} // namespace Slic3r
