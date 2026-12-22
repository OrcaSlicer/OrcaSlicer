#pragma once

#include "PathPreviewPlayback.hpp"

#include <cstddef>
#include <vector>

namespace Slic3r {
namespace GUI {

// Maps between a playback position (a layer and how far through its moves) and the estimated print time
// at that point, so the whole print can be shown and scrubbed on one timeline.
//
// It knows each layer's estimated duration and assumes the time is spread evenly over the layer's moves.
// That puts a position at most one layer's duration off, which on a timeline as wide as the preview's moves
// slider is less than one layer's share of it.
class PathPreviewTimeline
{
public:
    // Each layer's estimated duration in seconds, in layer order. Negative durations count as zero.
    void set_layer_times(const std::vector<float>& durations);

    bool   empty() const { return m_ends.empty(); }
    size_t layers_count() const { return m_ends.size(); }
    // The estimated time of the whole print, in seconds.
    double total() const { return m_ends.empty() ? 0.0 : m_ends.back(); }

    // The print time, in seconds, at a position. Layers past the last one are at the end.
    double time_at(const PathPreviewPosition& pos) const;
    // The position at a print time, which is clamped to the print. A layer that takes no time is shown
    // whole, so the position never lands inside one.
    PathPreviewPosition position_at(double time) const;

private:
    double layer_start(size_t layer) const { return layer == 0 ? 0.0 : m_ends[layer - 1]; }

    // Where each layer ends, in seconds from the start of the print.
    std::vector<double> m_ends;
};

} // namespace GUI
} // namespace Slic3r
