#include "PathPreviewTimeline.hpp"
#include "PathPreviewPlayback.hpp"

#include <algorithm>
#include <cstddef>
#include <vector>

namespace Slic3r {
namespace GUI {

void PathPreviewTimeline::set_layer_times(const std::vector<float>& durations)
{
    m_ends.clear();
    m_ends.reserve(durations.size());
    double end = 0.0;
    for (float duration : durations) {
        end += std::max(0.0, double(duration));
        m_ends.push_back(end);
    }
}

double PathPreviewTimeline::time_at(const PathPreviewPosition& pos) const
{
    if (m_ends.empty() || pos.layer < 0)
        return 0.0;
    const size_t layer = size_t(pos.layer);
    if (layer >= m_ends.size())
        return total();
    const double start = layer_start(layer);
    return start + std::clamp(pos.progress, 0.0, 1.0) * (m_ends[layer] - start);
}

PathPreviewPosition PathPreviewTimeline::position_at(double time) const
{
    PathPreviewPosition pos;
    if (m_ends.empty())
        return pos;

    time = std::clamp(time, 0.0, total());
    // The first layer that ends after `time`; at the very end, the last layer.
    const auto   it    = std::upper_bound(m_ends.begin(), m_ends.end(), time);
    const size_t layer = it == m_ends.end() ? m_ends.size() - 1 : size_t(it - m_ends.begin());

    const double start    = layer_start(layer);
    const double duration = m_ends[layer] - start;
    pos.layer             = int(layer);
    pos.progress          = duration > 0.0 ? std::clamp((time - start) / duration, 0.0, 1.0) : 1.0;
    return pos;
}

} // namespace GUI
} // namespace Slic3r
