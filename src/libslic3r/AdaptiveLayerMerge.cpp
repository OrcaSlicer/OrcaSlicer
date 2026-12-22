#include "AdaptiveLayerMerge.hpp"

#include "libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

namespace Slic3r {

bool AdaptiveLayerHeightRange::contains(double height) const
{
    return height >= min_height - EPSILON && height <= max_height + EPSILON;
}

// The printable layer height window of a single nozzle diameter, derived from the diameter itself:
// 0.2 -> 0.04..0.14, 0.4 -> 0.08..0.28, 0.6 -> 0.12..0.42, 0.8 -> 0.16..0.56.
// min_layer_height / max_layer_height cannot be used here: those options are indexed by extruder, so on a
// machine carrying more nozzle diameters than extruders ConfigOptionFloats::get_at() falls back to the
// first slot (values.front(), see Config.hpp) and silently returns the window of a different nozzle.
AdaptiveLayerHeightRange adaptive_layer_height_range(double nozzle_diameter)
{
    return { 0.2 * nozzle_diameter, 0.7 * nozzle_diameter };
}

size_t adaptive_layer_band_size(double nozzle_diameter, double min_nozzle_diameter, double base_layer_height)
{
    if (nozzle_diameter <= EPSILON || min_nozzle_diameter <= EPSILON || base_layer_height <= EPSILON)
        return 1;

    const AdaptiveLayerHeightRange range = adaptive_layer_height_range(nozzle_diameter);
    // The layer stack is sliced for the smallest nozzle, so the diameter ratio is the number of layers a
    // larger nozzle covers with one extrusion.
    size_t size = size_t(std::max(1., std::floor(nozzle_diameter / min_nozzle_diameter + 0.5)));
    // A base layer height chosen well below what the smallest nozzle needs leaves the ratio too thin to
    // extrude, so the band grows until the nozzle can lay it down in one go.
    while (double(size) * base_layer_height + EPSILON < range.min_height)
        ++size;
    // The window wins over the ratio: a band the nozzle cannot extrude is worse than a thinner one.
    while (size > 1 && double(size) * base_layer_height > range.max_height + EPSILON)
        -- size;
    return double(size) * base_layer_height + EPSILON < range.min_height ? 1 : size;
}

// Cut a span of layers into consecutive printable groups that stay as close as possible to the nozzle's
// fixed band size. Returns false when no split works, which means the span cannot be extruded by this nozzle.
bool split_adaptive_layer_span(
    const std::vector<double>              &layer_heights,
    size_t                                  bottom_idx,
    size_t                                  top_idx,
    size_t                                  preferred_band_size,
    const AdaptiveLayerHeightRange         &height_range,
    std::vector<std::pair<size_t, size_t>> &groups)
{
    groups.clear();
    if (bottom_idx > top_idx || top_idx >= layer_heights.size() || preferred_band_size == 0)
        return false;
    const size_t layer_count = top_idx - bottom_idx + 1;
    // cost[i] is the total distance from the preferred band size over the first i layers.
    const size_t unreachable = std::numeric_limits<size_t>::max();
    std::vector<size_t> cost(layer_count + 1, unreachable);
    std::vector<size_t> prev(layer_count + 1, 0);
    cost[0] = 0;
    for (size_t end = 1; end <= layer_count; ++end) {
        double height = 0.;
        for (size_t begin = end; begin-- > 0;) {
            height += layer_heights[bottom_idx + begin];
            if (height > height_range.max_height + EPSILON)
                break;
            if (cost[begin] == unreachable || ! height_range.contains(height))
                continue;
            const size_t size    = end - begin;
            const size_t penalty = size > preferred_band_size ? size - preferred_band_size :
                                                                  preferred_band_size - size;
            // Prefer the thicker final band when two covers deviate equally from the fixed grid.
            if (cost[begin] + penalty <= cost[end]) {
                cost[end] = cost[begin] + penalty;
                prev[end] = begin;
            }
        }
    }
    if (cost[layer_count] == unreachable)
        return false;

    for (size_t end = layer_count; end > 0; end = prev[end])
        groups.emplace_back(bottom_idx + prev[end], bottom_idx + end - 1);
    std::reverse(groups.begin(), groups.end());
    return true;
}

} // namespace Slic3r
