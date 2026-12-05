#pragma once

#include "PathPreviewPlayback.hpp"

#include <wx/timer.h>

#include <chrono>
#include <optional>

namespace Slic3r {
namespace GUI {

class GLCanvas3D;

// Plays the preview's toolpaths back by moving its sliders: the layers slider's higher thumb climbs layer by
// layer and, in Moves mode, the moves slider sweeps through each layer. The sliders stay the timeline, so
// everything they already show (the layer range, the tool marker, the G-code window) follows playback, and
// the user can grab a slider or press an arrow key at any time.
//
// PathPreviewPlayback holds the timing rules; this class reads the sliders, drives that clock from a timer
// and writes the result back.
class PathPreviewPlayer
{
public:
    explicit PathPreviewPlayer(GLCanvas3D& canvas);
    ~PathPreviewPlayer();

    PathPreviewPlayback&       playback() { return m_playback; }
    const PathPreviewPlayback& playback() const { return m_playback; }
    bool                       is_playing() const { return m_playback.is_playing(); }

    // Plays from where the sliders are, or pauses.
    void toggle_play();
    void pause();

    // Advances playback by `dt` seconds and moves the sliders there. Returns whether a slider moved.
    bool advance(double dt);

    // Draws the play/pause button just left of the moves slider, styled to match it, and the speed and mode
    // menu it opens on a right-click. Call it in the ImGui frame, after the sliders, so it lines up with
    // where the moves slider was drawn this frame.
    void render();

private:
    // The round button with a play or pause sign. Returns whether it was clicked.
    bool render_button(float diameter);
    // The right-click menu: how playback steps (move by move or layer by layer) and how fast.
    void render_menu(float scale);
    // The speed and mode are kept in the app config, so playback runs the same way the next time.
    void load_settings();
    void save_settings() const;

    struct SliderValues
    {
        int  layer = 0;
        int  move  = 0;
        bool operator==(const SliderValues& other) const { return layer == other.layer && move == other.move; }
        bool operator!=(const SliderValues& other) const { return !(*this == other); }
    };

    SliderValues        slider_values() const;
    PathPreviewPosition position_from_sliders() const;
    // Moves the sliders to `pos`. A new layer is applied at once, because the moves slider only gets that
    // layer's moves once the layer change reaches the viewer.
    void show(const PathPreviewPosition& pos);
    void on_timer();
    void stop_timer();

    GLCanvas3D&         m_canvas;
    PathPreviewPlayback m_playback;
    // Where playback is, unrounded: the moves slider only holds whole moves.
    PathPreviewPosition m_position;
    // What playback last set the sliders to. When they no longer match, the user moved a slider, and
    // playback goes on from there.
    std::optional<SliderValues> m_shown;

    wxTimer                               m_timer;
    std::chrono::steady_clock::time_point m_last_tick;
};

} // namespace GUI
} // namespace Slic3r
