#include "PathPreviewPlayback.hpp"

#include <algorithm>
#include <vector>

namespace Slic3r {
namespace GUI {

const std::vector<double>& PathPreviewPlayback::speeds()
{
    static const std::vector<double> values{0.25, 0.5, 1.0, 2.0, 4.0, 8.0, 16.0};
    return values;
}

void PathPreviewPlayback::set_mode(Mode mode)
{
    if (m_mode != mode) {
        m_mode       = mode;
        m_layer_time = 0.0;
    }
}

void PathPreviewPlayback::set_speed(double speed)
{
    if (speed > 0.0)
        m_speed = speed;
}

PathPreviewPosition PathPreviewPlayback::play(PathPreviewPosition pos, int first_layer, int last_layer)
{
    // Layers mode always shows a layer whole, so it is at the end as soon as it shows the last layer.
    const bool at_end = pos.layer >= last_layer && (m_mode == Mode::Layers || pos.progress >= 1.0);
    if (at_end) {
        pos.layer    = first_layer;
        pos.progress = 0.0;
    }
    if (m_mode == Mode::Layers)
        pos.progress = 1.0;

    m_layer_time = 0.0;
    m_playing    = true;
    return pos;
}

void PathPreviewPlayback::pause()
{
    m_playing    = false;
    m_layer_time = 0.0;
}

PathPreviewPosition PathPreviewPlayback::advance(PathPreviewPosition pos, int last_layer, double dt)
{
    if (!m_playing || dt <= 0.0)
        return pos;

    if (m_mode == Mode::Moves) {
        pos.progress += dt * m_speed / MovesSecondsPerLayer;
        // Carry what is left over into the next layer rather than dropping it, so the pace stays even.
        while (pos.progress >= 1.0 && pos.layer < last_layer) {
            pos.progress -= 1.0;
            ++pos.layer;
        }
        if (pos.layer >= last_layer && pos.progress >= 1.0) {
            pos.progress = 1.0;
            pause();
        }
        return pos;
    }

    // Layers mode: one whole layer every LayersSecondsPerLayer / speed seconds.
    pos.progress                  = 1.0;
    m_layer_time                 += dt;
    const double seconds_per_layer = LayersSecondsPerLayer / m_speed;
    while (m_layer_time >= seconds_per_layer && pos.layer < last_layer) {
        m_layer_time -= seconds_per_layer;
        ++pos.layer;
    }
    if (pos.layer >= last_layer)
        pause();
    return pos;
}

} // namespace GUI
} // namespace Slic3r
