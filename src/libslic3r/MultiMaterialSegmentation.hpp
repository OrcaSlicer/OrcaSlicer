#ifndef slic3r_MultiMaterialSegmentation_hpp_
#define slic3r_MultiMaterialSegmentation_hpp_

#include <cstddef>
#include <functional>
#include <utility>
#include <vector>

#include <boost/polygon/polygon.hpp>

#include "Line.hpp"
#include "Point.hpp"
#include "libslic3r.h"

namespace Slic3r {

class ExPolygon;
class ModelVolume;
class PrintObject;
class PrintConfig;
class PrintObjectConfig;
class PrintRegionConfig;
class FacetsAnnotation;

using ExPolygons = std::vector<ExPolygon>;

struct ColoredLine
{
    Line line;
    int  color;
    int  poly_idx       = -1;
    int  local_line_idx = -1;
};

using ColoredLines = std::vector<ColoredLine>;

enum class IncludeTopAndBottomLayers {
    Yes,
    No
};

struct ModelVolumeFacetsInfo {
    const FacetsAnnotation &facets_annotation;
    // Indicate if model volume is painted.
    const bool              is_painted;
    // Indicate if the default extruder (TriangleStateType::NONE) should be replaced with the volume extruder.
    const bool              replace_default_extruder;
};

struct SegmentationDepthParams {
    // Legacy absolute max width in mm (0 disables). Used only when depth_percent >= 100.
    float max_width          = 0.f;
    // Legacy alternating-layer interlocking depth in mm (0 disables). Used only when depth_percent >= 100.
    float interlocking_depth = 0.f;
    // Percentage of local inscribed radius via 2D Voronoi MAT (0..100). 100 reaches the center.
    float depth_percent      = 100.f;
    // Minimum number of wall lines across a painted side strip (normalized to an even integer in [2, 100]).
    int   min_walls          = 2;
    // Enable shape-adaptive bidirectional Z-axis smoothing (capped at 32 layers).
    bool  smooth_transition  = true;
    // Explicit base filament override (0 = follow object's own filament; 1..N = 1-based filament slot).
    int   base_filament      = 0;
};

// Normalizes Paint minimum wall lines to an even integer in [2, 100].
int normalize_min_paint_walls(int min_walls);

// Returns segmentation based on painting in segmentation gizmos.
std::vector<std::vector<ExPolygons>> segmentation_by_painting(const PrintObject                                               &print_object,
                                                              const std::function<ModelVolumeFacetsInfo(const ModelVolume &)> &extract_facets_info,
                                                              size_t                                                           num_facets_states,
                                                              const SegmentationDepthParams                                   &depth_params,
                                                              bool                                                             segmentation_interlocking_beam,
                                                              IncludeTopAndBottomLayers                                        include_top_and_bottom_layers,
                                                              const std::function<void()>                                     &throw_on_cancel_callback);

// Returns multi-material segmentation based on painting in multi-material segmentation gizmo
std::vector<std::vector<ExPolygons>> multi_material_segmentation_by_painting(const PrintObject &print_object, const std::function<void()> &throw_on_cancel_callback);

// Returns fuzzy skin segmentation based on painting in fuzzy skin segmentation gizmo
std::vector<std::vector<ExPolygons>> fuzzy_skin_segmentation_by_painting(const PrintObject &print_object, const std::function<void()> &throw_on_cancel_callback);

// Returns the part of each layer of a painted modifier's slices that its paint covers.
std::vector<ExPolygons> painted_modifier_segmentation(const PrintObject             &print_object,
                                                      const ModelVolume             &painted_modifier,
                                                      const std::vector<ExPolygons> &slices,
                                                      const std::function<void()>   &throw_on_cancel_callback);

// Effective outer-wall line width for a region, resolved against its own nozzle with PrintRegion::flow's fallback.
double resolve_outer_wall_line_width(const PrintRegionConfig &region_config, const PrintObjectConfig &object_config, const PrintConfig &print_config);

} // namespace Slic3r

namespace boost::polygon {
template<> struct geometry_concept<Slic3r::ColoredLine>
{
    typedef segment_concept type;
};

template<> struct segment_traits<Slic3r::ColoredLine>
{
    typedef coord_t       coordinate_type;
    typedef Slic3r::Point point_type;

    static inline point_type get(const Slic3r::ColoredLine &line, const direction_1d &dir)
    {
        return dir.to_int() ? line.line.b : line.line.a;
    }
};
} // namespace boost::polygon

#endif // slic3r_MultiMaterialSegmentation_hpp_
