#include "FrameStats.hpp"
#include "SceneBenchmark.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <optional>
#include <ratio>
#include <utility>
#include <vector>

namespace Slic3r {
namespace GUI {

void FrameStats::add(Clock::time_point start, Clock::time_point end, Kind kind)
{
    m_frames[m_next] = {end, std::chrono::duration<double, std::milli>(end - start).count(), kind};
    m_next           = (m_next + 1) % LAST_FRAMES;
    m_count          = std::min(m_count + 1, LAST_FRAMES);
}

FrameStats::Summary FrameStats::summary(Clock::time_point now) const
{
    Summary             summary;
    std::vector<double> all;
    double              scene_sum = 0.0, overlay_sum = 0.0;
    int                 scene_count = 0, overlay_count = 0;
    for (std::size_t i = 0; i < m_count; ++i) {
        const Frame& f = m_frames[i];
        all.push_back(f.ms);
        if (f.kind == Kind::Scene) {
            scene_sum += f.ms;
            ++scene_count;
        } else {
            overlay_sum += f.ms;
            ++overlay_count;
        }
        if (now - f.end <= std::chrono::seconds(1) && f.end <= now) {
            ++summary.frames;
            if (f.kind == Kind::Scene)
                ++summary.scene;
            else if (f.kind == Kind::Cached)
                ++summary.cached;
            else
                ++summary.unchanged;
        }
    }
    if (all.empty())
        return summary;
    const FrameTimeStats times = frame_time_stats(std::move(all));
    summary.mean_ms            = times.average_ms;
    summary.p95_ms             = times.p95_ms;
    if (scene_count > 0)
        summary.scene_mean_ms = scene_sum / scene_count;
    if (overlay_count > 0)
        summary.overlay_mean_ms = overlay_sum / overlay_count;
    return summary;
}

void FrameStats::reset()
{
    m_count = 0;
    m_next  = 0;
}

} // namespace GUI
} // namespace Slic3r
