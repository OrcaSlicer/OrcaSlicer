#ifndef slic3r_AdaptiveLayerMerge_hpp_
#define slic3r_AdaptiveLayerMerge_hpp_

#include <cstddef>
#include <utility>
#include <vector>

namespace Slic3r {

struct AdaptiveLayerHeightRange
{
    double min_height { 0. };
    double max_height { 0. };

    bool contains(double height) const;
};

AdaptiveLayerHeightRange adaptive_layer_height_range(double nozzle_diameter);

// How many base layers one nozzle merges into a single extrusion. The whole print is sliced at the layer
// height of its smallest nozzle, so a larger nozzle simply keeps one layer out of every diameter-ratio
// layers: a 0.8 nozzle next to a 0.2 one keeps one contour out of every four. The ratio is corrected when
// the resulting thickness falls outside what the nozzle can actually extrude. Returns 1 when the nozzle
// has to print every layer on its own.
size_t adaptive_layer_band_size(double nozzle_diameter, double min_nozzle_diameter, double base_layer_height);

// Cut a continuous Z span into printable groups as close as possible to preferred_band_size. Used by the
// wipe tower, which merges whole slabs and has no per-region geometry to decimate.
bool split_adaptive_layer_span(
    const std::vector<double>              &layer_heights,
    size_t                                  bottom_idx,
    size_t                                  top_idx,
    size_t                                  preferred_band_size,
    const AdaptiveLayerHeightRange         &height_range,
    std::vector<std::pair<size_t, size_t>> &groups);

} // namespace Slic3r

#endif
