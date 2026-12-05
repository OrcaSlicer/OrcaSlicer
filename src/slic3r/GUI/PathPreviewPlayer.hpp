#pragma once

#include "Camera.hpp"
#include "PathPreviewCameraMotion.hpp"
#include "PathPreviewPlayback.hpp"
#include "PathPreviewTimeline.hpp"

#include <wx/timer.h>

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace Slic3r {
namespace GUI {

class GLCanvas3D;
class IMSlider;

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
    // Stops playback and hides the timeline until play is pressed again, for when the user leaves the Preview.
    void leave();

    // Advances playback by `dt` seconds and moves the sliders there. Returns whether a slider moved.
    bool advance(double dt);

    // Draws the play/pause button just left of the moves slider, styled to match it, the speed and mode menu
    // it opens on a right-click, and the whole-print timeline above the slider. Call it in the ImGui frame,
    // after the sliders, so it lines up with where the moves slider was drawn this frame.
    void render();

private:
    // The round button with a play or pause sign. Returns whether it was clicked.
    bool render_button(float diameter);
    // The right-click menu: how playback steps (move by move or layer by layer) and how fast.
    void render_menu(float scale);
    // The speed and mode are kept in the app config, so playback runs the same way the next time.
    void load_settings();
    void save_settings() const;

    // The Camera submenu of the right-click menu. Returns whether a setting changed.
    bool render_camera_menu();
    // Moves the camera by what m_camera_motion makes of a playback step of `dt` seconds.
    // A submenu of a camera motion's speed presets and a slider for a custom rate of up to `max` degrees per
    // second. Returns whether the user changed it.
    static bool render_camera_speed_menu(const std::string&               title,
                                         const char*                      slider_id,
                                         PathPreviewCameraMotion::Speed&  speed,
                                         double&                          custom,
                                         double (*preset)(PathPreviewCameraMotion::Speed),
                                         double max);
    void        move_camera(double dt);

    // The whole print on one strip just above the moves slider: the time played so far fills it up to a
    // playhead, a label gives the elapsed and total time, and dragging it scrubs through the print.
    void render_timeline(const IMSlider& moves, float rail_high);
    // Loads the viewer's layer times into m_timeline when they changed. Returns whether the timeline can be
    // shown: it needs a time for every layer of the layers slider.
    bool update_timeline();
    // Jumps to `pos` after the current frame, pausing playback, as grabbing a slider does. It is deferred
    // because moving to another layer reloads the moves slider, which must not happen while it is drawn.
    void seek_later(const PathPreviewPosition& pos);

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
    // How the camera moves while playing; all off unless the user turns a motion on.
    PathPreviewCameraMotion m_camera_motion;
    // The layer height the camera has followed to while playing; set from the layer shown on the first step
    // and cleared whenever playback stops, so each play follows from where the user framed the view.
    std::optional<double> m_followed_z;
    // The camera as it was when playback started, to put back when it stops; set only when the camera moves
    // and the user asked for it back.
    std::optional<Camera> m_camera_before_play;
    // Where playback is, unrounded: the moves slider only holds whole moves.
    PathPreviewPosition m_position;
    // What playback last set the sliders to. When they no longer match, the user moved a slider, and
    // playback goes on from there.
    std::optional<SliderValues> m_shown;

    PathPreviewTimeline m_timeline;
    // The timeline shows once play has been pressed, and stays until the user leaves the Preview, so it
    // only takes room under the preview once someone uses playback.
    bool m_timeline_shown = false;
    // The layer times m_timeline was built from, to notice a new slice.
    std::vector<float> m_timeline_times;

    wxTimer                               m_timer;
    std::chrono::steady_clock::time_point m_last_tick;
};

} // namespace GUI
} // namespace Slic3r
