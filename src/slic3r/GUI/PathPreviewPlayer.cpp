#include "PathPreviewPlayer.hpp"

#include "GCodeViewer.hpp"
#include "GLCanvas3D.hpp"
#include "IMSlider.hpp"

#include <algorithm>
#include <cmath>

namespace Slic3r {
namespace GUI {

namespace {
// 10 ms rather than 16: Windows timers tick every 15.6 ms, so a 16 ms timer fires on every other tick
// (about 32 fps). The step is measured, not assumed, so the rate only sets how smooth playback looks.
constexpr int TimerIntervalMs = 10;
// A step longer than this (the app was busy, or a modal dialog was open) is cut down to it, so playback
// doesn't jump ahead when the app wakes up.
constexpr double MaxStepSeconds = 0.1;
} // namespace

PathPreviewPlayer::PathPreviewPlayer(GLCanvas3D& canvas) : m_canvas(canvas)
{
    m_timer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { on_timer(); });
}

PathPreviewPlayer::~PathPreviewPlayer() { m_timer.Stop(); }

void PathPreviewPlayer::toggle_play()
{
    if (is_playing()) {
        pause();
        return;
    }

    GCodeViewer& viewer = m_canvas.get_gcode_viewer();
    if (!viewer.has_data())
        return;

    IMSlider* layers = viewer.get_layers_slider();
    // Playing again from the end starts from the lower thumb, so a range the user picked plays again whole.
    // In one-layer view both thumbs sit together, so it starts from the bottom of the print instead.
    const int first_layer = layers->is_one_layer() ? layers->GetMinValue() : layers->GetLowerValue();

    m_position = m_playback.play(position_from_sliders(), first_layer, layers->GetMaxValue());
    show(m_position);

    m_last_tick = std::chrono::steady_clock::now();
    m_timer.Start(TimerIntervalMs);
}

void PathPreviewPlayer::pause()
{
    m_playback.pause();
    stop_timer();
}

bool PathPreviewPlayer::advance(double dt)
{
    GCodeViewer& viewer = m_canvas.get_gcode_viewer();
    // A new slice can take the toolpaths away while playing, and a slider held by the mouse belongs to the
    // user: either way, stop.
    if (!viewer.has_data() || viewer.is_slider_dragging()) {
        pause();
        return false;
    }

    // An arrow key or a click on a slider moved it since the last step: go on from where the user put it.
    if (m_shown != slider_values())
        m_position = position_from_sliders();

    const PathPreviewPosition next = m_playback.advance(m_position, viewer.get_layers_slider()->GetMaxValue(), dt);
    m_position                     = next;
    const SliderValues before      = slider_values();
    show(next);
    if (!is_playing())
        stop_timer();
    return slider_values() != before;
}

PathPreviewPlayer::SliderValues PathPreviewPlayer::slider_values() const
{
    GCodeViewer& viewer = m_canvas.get_gcode_viewer();
    return {viewer.get_layers_slider()->GetHigherValue(), viewer.get_moves_slider()->GetHigherValue()};
}

PathPreviewPosition PathPreviewPlayer::position_from_sliders() const
{
    GCodeViewer&    viewer = m_canvas.get_gcode_viewer();
    const IMSlider* moves  = viewer.get_moves_slider();
    const int       span   = moves->GetMaxValue() - moves->GetMinValue();

    PathPreviewPosition pos;
    pos.layer    = viewer.get_layers_slider()->GetHigherValue();
    // A layer with a single move is either not started or done; call it done.
    pos.progress = span > 0 ? double(moves->GetHigherValue() - moves->GetMinValue()) / double(span) : 1.0;
    return pos;
}

void PathPreviewPlayer::show(const PathPreviewPosition& pos)
{
    GCodeViewer& viewer = m_canvas.get_gcode_viewer();
    IMSlider*    layers = viewer.get_layers_slider();
    IMSlider*    moves  = viewer.get_moves_slider();

    if (layers->GetHigherValue() != pos.layer) {
        layers->SetHigherValue(pos.layer);
        // In one-layer view the lower thumb follows, as it does for the arrow keys.
        if (layers->is_one_layer())
            layers->SetLowerValue(layers->GetHigherValue());
        // Hand the new layer to the viewer now: that is what loads its moves into the moves slider.
        m_canvas.apply_gcode_sliders();
    }

    const int min_move = moves->GetMinValue();
    const int max_move = moves->GetMaxValue();
    const int move     = min_move + int(std::lround(std::clamp(pos.progress, 0.0, 1.0) * double(max_move - min_move)));
    if (moves->GetHigherValue() != move)
        moves->SetHigherValue(move);

    m_shown = slider_values();
    m_canvas.set_as_dirty();
    m_canvas.request_extra_frame();
}

void PathPreviewPlayer::on_timer()
{
    const auto   now = std::chrono::steady_clock::now();
    const double dt  = std::min(std::chrono::duration<double>(now - m_last_tick).count(), MaxStepSeconds);
    m_last_tick      = now;
    advance(dt);
}

void PathPreviewPlayer::stop_timer()
{
    if (m_timer.IsRunning())
        m_timer.Stop();
    m_shown.reset();
}

} // namespace GUI
} // namespace Slic3r
