#include "PathPreviewPlayer.hpp"

#include "GCodeViewer.hpp"
#include "GLCanvas3D.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Camera.hpp"
#include "PathPreviewCameraMotion.hpp"
#include "IMSlider.hpp"
#include "ImGuiWrapper.hpp"
#include "Plater.hpp"
#include "libslic3r/AppConfig.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/format.hpp"

#include <wx/glcanvas.h>
#include <wx/timer.h>

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace Slic3r {
namespace GUI {

namespace {
// 10 ms rather than 16: Windows timers tick every 15.6 ms, so a 16 ms timer fires on every other tick
// (about 32 fps). The step is measured, not assumed, so the rate only sets how smooth playback looks.
constexpr int TimerIntervalMs = 10;
// A step longer than this (the app was busy, or a modal dialog was open) is cut down to it, so playback
// doesn't jump ahead when the app wakes up.
constexpr double MaxStepSeconds = 0.1;

// The button's size and its gap to the moves slider, relative to the height of the slider's rail.
constexpr float ButtonToRail = 1.25f;
constexpr float GapToRail    = 0.4f;

// The timeline strip's height, its track's, the playhead's radius and the strip's gap to the rail below,
// relative to the height of the moves slider's rail.
constexpr float StripToRail    = 0.5f;
constexpr float TrackToRail    = 0.18f;
constexpr float PlayheadToRail = 0.3f;

constexpr const char* MenuPopupId = "path_preview_player_menu";

// A print time as Orca shows estimated times elsewhere: "35m18s", "1h2m".
std::string time_label(double seconds) { return short_time(get_time_dhms(float(seconds))); }

// App config keys and the values the mode is saved as.
constexpr const char* SpeedKey   = "path_preview_speed";
constexpr const char* ModeKey    = "path_preview_mode";
constexpr const char* ModeMoves  = "moves";
constexpr const char* ModeLayers = "layers";
constexpr const char* CameraOrbitKey      = "path_preview_camera_orbit";
constexpr const char* CameraOrbitSpeedKey = "path_preview_camera_orbit_speed";
constexpr const char* CameraOrbitCustomKey = "path_preview_camera_orbit_custom";
constexpr const char* CameraFollowKey     = "path_preview_camera_follow_layer";
constexpr const char* CameraTiltKey       = "path_preview_camera_tilt";
constexpr const char* CameraTiltSpeedKey  = "path_preview_camera_tilt_speed";
constexpr const char* CameraTiltCustomKey = "path_preview_camera_tilt_custom";
constexpr const char* CameraReturnKey     = "path_preview_camera_return";

using CameraSpeed = PathPreviewCameraMotion::Speed;
using Tilt        = PathPreviewCameraMotion::Tilt;

// A camera motion's speed as it is saved.
const char* camera_speed_key(CameraSpeed speed)
{
    switch (speed) {
    case CameraSpeed::Slow: return "slow";
    case CameraSpeed::Fast: return "fast";
    case CameraSpeed::Custom: return "custom";
    default: return "normal";
    }
}

void load_camera_speed(const AppConfig& config, const char* speed_key, const char* custom_key, CameraSpeed& speed, double& custom)
{
    const std::string saved = config.get(speed_key);
    for (CameraSpeed s : {CameraSpeed::Slow, CameraSpeed::Normal, CameraSpeed::Fast, CameraSpeed::Custom})
        if (saved == camera_speed_key(s))
            speed = s;
    const std::string saved_custom = config.get(custom_key);
    if (!saved_custom.empty())
        custom = string_to_double_decimal_point(saved_custom);
}

// A tilt as it is saved.
const char* tilt_key(Tilt tilt)
{
    switch (tilt) {
    case Tilt::Up: return "up";
    case Tilt::Down: return "down";
    default: return "off";
    }
}

// A speed as the menu shows it and as it is saved: "0.25x", "1x", "16x".
std::string speed_label(double speed)
{
    char buf[16];
    std::snprintf(buf, sizeof(buf), "%gx", speed);
    return buf;
}

// The moves slider's tooltip look (IMSlider::show_tooltip), so the button's tooltip matches it.
void slider_tooltip(const std::string& text, float scale)
{
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, {6 * scale, 3 * scale});
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 3 * scale);
    ImGui::PushStyleColor(ImGuiCol_PopupBg, ImGuiWrapper::COL_WINDOW_BACKGROUND);
    ImGui::PushStyleColor(ImGuiCol_Border, {0, 0, 0, 0});
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.00f, 1.00f, 1.00f, 1.00f));
    ImGui::BeginTooltip();
    ImGui::TextUnformatted(text.c_str());
    ImGui::EndTooltip();
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);
}

// A menu item that can be the current choice, marked with a check mark. menu_item_with_icon() lays out a
// column for that mark on the right but does not draw it in a vertical menu, so it is drawn here, in the
// accent colour, or in white over the accent-coloured hover. Returns whether the item was clicked.
bool menu_choice(const std::string& label, bool current, bool enabled = true)
{
    bool       hovered = false;
    const bool clicked = menu_item_with_icon(label.c_str(), "", ImVec2(0, 0), 0, false, enabled, &hovered);
    if (current) {
        const float  font = ImGui::GetFontSize();
        const ImVec2 max  = ImGui::GetItemRectMax();
        const ImVec2 min  = ImGui::GetItemRectMin();
        const ImU32  col  = hovered ? IM_COL32_WHITE : ImGui::GetColorU32(ImGuiWrapper::COL_ORCA);
        ImGui::RenderCheckMark(ImGui::GetWindowDrawList(), ImVec2(max.x - 0.9f * font, 0.5f * (min.y + max.y) - 0.3f * font), col,
                               0.6f * font);
    }
    return clicked;
}
} // namespace

PathPreviewPlayer::PathPreviewPlayer(GLCanvas3D& canvas) : m_canvas(canvas)
{
    m_timer.Bind(wxEVT_TIMER, [this](wxTimerEvent&) { on_timer(); });
    load_settings();
}

void PathPreviewPlayer::load_settings()
{
    const AppConfig* config = wxGetApp().app_config;
    if (config == nullptr)
        return;
    m_playback.set_mode(config->get(ModeKey) == ModeLayers ? PathPreviewPlayback::Mode::Layers : PathPreviewPlayback::Mode::Moves);
    // Only the offered speeds are taken, so a hand-edited or stale value falls back to the default.
    const std::string saved = config->get(SpeedKey);
    for (double speed : PathPreviewPlayback::speeds())
        if (saved == speed_label(speed))
            m_playback.set_speed(speed);

    m_camera_motion.orbit = config->get(CameraOrbitKey) == "1";
    load_camera_speed(*config, CameraOrbitSpeedKey, CameraOrbitCustomKey, m_camera_motion.orbit_speed, m_camera_motion.orbit_custom);
    m_camera_motion.follow_layer = config->get(CameraFollowKey) == "1";
    const std::string tilt       = config->get(CameraTiltKey);
    for (Tilt t : {Tilt::Off, Tilt::Up, Tilt::Down})
        if (tilt == tilt_key(t))
            m_camera_motion.tilt = t;
    load_camera_speed(*config, CameraTiltSpeedKey, CameraTiltCustomKey, m_camera_motion.tilt_speed, m_camera_motion.tilt_custom);
    m_camera_motion.return_when_stopped = config->get(CameraReturnKey) == "1";
}

void PathPreviewPlayer::save_settings() const
{
    AppConfig* config = wxGetApp().app_config;
    if (config == nullptr)
        return;
    config->set(ModeKey, m_playback.mode() == PathPreviewPlayback::Mode::Layers ? ModeLayers : ModeMoves);
    config->set(SpeedKey, speed_label(m_playback.speed()));
    config->set(CameraOrbitKey, m_camera_motion.orbit ? "1" : "0");
    config->set(CameraOrbitSpeedKey, camera_speed_key(m_camera_motion.orbit_speed));
    config->set(CameraOrbitCustomKey, float_to_string_decimal_point(m_camera_motion.orbit_custom));
    config->set(CameraFollowKey, m_camera_motion.follow_layer ? "1" : "0");
    config->set(CameraTiltKey, tilt_key(m_camera_motion.tilt));
    config->set(CameraTiltSpeedKey, camera_speed_key(m_camera_motion.tilt_speed));
    config->set(CameraTiltCustomKey, float_to_string_decimal_point(m_camera_motion.tilt_custom));
    config->set(CameraReturnKey, m_camera_motion.return_when_stopped ? "1" : "0");
}

PathPreviewPlayer::~PathPreviewPlayer() { m_timer.Stop(); }

void PathPreviewPlayer::toggle_play()
{
    m_timeline_shown = true;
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

    if (m_camera_motion.return_when_stopped && m_camera_motion.any())
        m_camera_before_play = wxGetApp().plater()->get_camera();

    m_last_tick = std::chrono::steady_clock::now();
    m_timer.Start(TimerIntervalMs);
}

void PathPreviewPlayer::leave()
{
    pause();
    m_timeline_shown = false;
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
    move_camera(dt);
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

void PathPreviewPlayer::render()
{
    IMSlider*    moves     = m_canvas.get_gcode_viewer().get_moves_slider();
    const ImVec2 rail_min  = moves->rail_min();
    const ImVec2 rail_max  = moves->rail_max();
    const float  rail_high = rail_max.y - rail_min.y;
    // Nothing to line up with until the moves slider has been drawn once.
    if (rail_high <= 0.0f)
        return;

    const float diameter = ButtonToRail * rail_high;
    // Keep the slider's left end clear of the corner's navigator and round buttons, with room for this
    // button between them, so on a narrow canvas the button doesn't land on the corner. It takes effect
    // when the slider is next drawn.
    moves->set_left_clearance(m_canvas.get_canvas_toolbar_right() + 2.0f * GapToRail * rail_high + diameter);
    const float center_y = 0.5f * (rail_min.y + rail_max.y);

    ImGuiWrapper& imgui = *wxGetApp().imgui();
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    // The window hugs the button: at ImGui's default minimum size (32 px) it would be taller than the button,
    // which sits at its top, so the button would ride above the rail's centre line.
    ImGui::PushStyleVar(ImGuiStyleVar_WindowMinSize, ImVec2(1.0f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
    // The window's right edge sits a gap left of the rail, its middle level with the rail's.
    imgui.set_next_window_pos(rail_min.x - GapToRail * rail_high, center_y, ImGuiCond_Always, 1.0f, 0.5f);
    imgui.begin(std::string("path_preview_player"), ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                                        ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                                        ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);
    if (render_button(diameter))
        toggle_play();
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right))
        ImGui::OpenPopup(MenuPopupId);
    // No tooltip while the menu is open: it would cover the menu.
    if (ImGui::IsItemHovered() && !ImGui::IsPopupOpen(MenuPopupId))
        slider_tooltip(is_playing() ? _u8L_CONTEXT("Pause", "Toolpath playback") : _u8L("Play toolpaths (right-click for speed)"), moves->m_scale);
    render_menu(moves->m_scale);
    imgui.end();

    if (m_timeline_shown && update_timeline())
        render_timeline(*moves, rail_high);

    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
}

bool PathPreviewPlayer::update_timeline()
{
    const std::vector<float>& times = m_canvas.get_gcode_layers_times_cache();
    if (times != m_timeline_times) {
        m_timeline_times = times;
        m_timeline.set_layer_times(times);
    }
    // With a wipe tower and no sparse layers the viewer can count the layers differently from the slider,
    // and the times would land on the wrong layers; leave the timeline out rather than show it wrong.
    const IMSlider* layers = m_canvas.get_gcode_viewer().get_layers_slider();
    return m_timeline.total() > 0.0 && m_timeline.layers_count() == size_t(layers->GetMaxValue()) + 1;
}

void PathPreviewPlayer::render_timeline(const IMSlider& moves, float rail_high)
{
    const float  scale    = moves.m_scale;
    const ImVec2 rail_min = moves.rail_min();
    const ImVec2 rail_max = moves.rail_max();

    // The strip spans the rail and sits a gap above it, inside the slider's own strip of the canvas. On a layer
    // with codes inside it their labels take that place, so it moves up as GCodeViewer's position window does.
    const float  labels_high = moves.GetTicks().empty() ? 0.0f : IMSlider::TICK_LABELS_HEIGHT * scale;
    const float  strip_high = StripToRail * rail_high;
    const float  center_y   = rail_min.y - labels_high - GapToRail * rail_high - 0.5f * strip_high;
    const ImVec2 strip_min(rail_min.x, center_y - 0.5f * strip_high);
    const ImVec2 strip_max(rail_max.x, center_y + 0.5f * strip_high);
    // The track runs between the round ends, so the playhead stays inside the strip.
    const float track_x0 = strip_min.x + 0.5f * strip_high;
    const float track_x1 = strip_max.x - 0.5f * strip_high;
    if (track_x1 <= track_x0)
        return;

    const double total    = m_timeline.total();
    const double played   = m_timeline.time_at(position_from_sliders());
    const float  played_x = track_x0 + float(played / total) * (track_x1 - track_x0);

    // The window is as tall as the enlarged playhead, centred on the strip, so ImGui doesn't clip the playhead.
    const float   playhead_r = PlayheadToRail * rail_high;
    const float   ring       = 1.5f * scale;
    const float   window_h   = std::max(strip_high, 2.0f * (1.2f * playhead_r + ring));
    ImGuiWrapper& imgui      = *wxGetApp().imgui();
    imgui.set_next_window_pos(strip_min.x, center_y, ImGuiCond_Always, 0.0f, 0.5f);
    imgui.begin(std::string("path_preview_timeline"), ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                                          ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse |
                                                          ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize);
    // The moves slider's window covers this strip and comes to the front when it is clicked, which would
    // take the mouse from the strip; keep the strip on top of it. Not while a popup is open: that would
    // lift the strip over the popup too, such as the play button's or the slider's right-click menu.
    if (!ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel))
        ImGui::BringWindowToDisplayFront(ImGui::GetCurrentWindow());

    // The strip is the drag area. Pressing it pauses playback, as grabbing a slider does, and every frame it
    // is held jumps to the time under the mouse.
    ImGui::InvisibleButton("##timeline", ImVec2(strip_max.x - strip_min.x, window_h));
    const bool   hovered    = ImGui::IsItemHovered();
    const bool   held       = ImGui::IsItemActive();
    const float  mouse_x    = std::clamp(ImGui::GetIO().MousePos.x, track_x0, track_x1);
    const double mouse_time = total * double(mouse_x - track_x0) / double(track_x1 - track_x0);
    if (ImGui::IsItemActivated())
        pause();
    if (held)
        seek_later(m_timeline.position_at(mouse_time));

    // Drawn like the moves slider: the rail's background, a grey track, Orca's accent for what has played.
    ImDrawList* draw_list = ImGui::GetWindowDrawList();
    const ImU32 accent    = ImGui::GetColorU32(ImGuiWrapper::COL_ORCA);
    const float track_h   = TrackToRail * rail_high;
    draw_list->AddRectFilled(strip_min, strip_max, moves.rail_background_color(), 0.5f * strip_high);
    draw_list->AddRectFilled(ImVec2(track_x0, center_y - 0.5f * track_h), ImVec2(track_x1, center_y + 0.5f * track_h),
                             ImGui::GetColorU32(ImVec4(0.5f, 0.5f, 0.5f, 0.35f)), 0.5f * track_h);
    draw_list->AddRectFilled(ImVec2(track_x0, center_y - 0.5f * track_h), ImVec2(played_x, center_y + 0.5f * track_h), accent,
                             0.5f * track_h);
    // The playhead is a small copy of the slider's handle: an accent dot in a ring of the rail's colour. It
    // grows under the mouse, to show it can be dragged.
    const float head_r = playhead_r * (hovered || held ? 1.2f : 1.0f);
    draw_list->AddCircleFilled(ImVec2(played_x, center_y), head_r + ring, moves.rail_background_color(), 24);
    draw_list->AddCircleFilled(ImVec2(played_x, center_y), head_r, accent, 24);
    // Hovering shows the time under the mouse, to see where a click would jump to.
    if (hovered && !held)
        slider_tooltip(time_label(mouse_time), scale);
    imgui.end();

    // The elapsed and total time, just right of the strip, in a box like the moves slider's value label.
    // TRN Path preview timeline: the print time played back so far, then the whole print's.
    const std::string label   = format(_u8L("%1% / %2%"), time_label(played), time_label(total));
    const ImVec2      padding(5.0f * scale, 2.0f * scale);
    const ImVec2      text    = ImGui::CalcTextSize(label.c_str());
    const ImVec2      box(text.x + 2.0f * padding.x, text.y + 2.0f * padding.y);
    imgui.set_next_window_pos(strip_max.x + GapToRail * rail_high, center_y, ImGuiCond_Always, 0.0f, 0.5f);
    imgui.begin(std::string("path_preview_timeline_label"), ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                                                ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoScrollbar |
                                                                ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize |
                                                                ImGuiWindowFlags_NoInputs);
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy(box);
    ImDrawList*  label_list = ImGui::GetWindowDrawList();
    const ImVec2 box_max(pos.x + box.x, pos.y + box.y);
    label_list->AddRectFilled(pos, box_max, moves.rail_background_color(), 5.0f * scale);
    label_list->AddRect(pos, box_max, ImGui::GetColorU32(ImVec4(0.5f, 0.5f, 0.5f, 0.35f)), 5.0f * scale, 0, scale);
    label_list->AddText(ImVec2(pos.x + padding.x, pos.y + padding.y), ImGui::GetColorU32(ImGuiWrapper::COL_ORCA), label.c_str());
    imgui.end();
}

void PathPreviewPlayer::seek_later(const PathPreviewPosition& pos)
{
    // The canvas window owns the call, so it is dropped if the canvas goes away first.
    m_canvas.get_wxglcanvas()->CallAfter([this, pos]() {
        GCodeViewer& viewer = m_canvas.get_gcode_viewer();
        if (!viewer.has_data())
            return;
        pause();
        m_position = pos;
        show(pos);
    });
}

bool PathPreviewPlayer::render_button(float diameter)
{
    const IMSlider* moves   = m_canvas.get_gcode_viewer().get_moves_slider();
    const ImVec2    pos     = ImGui::GetCursorScreenPos();
    const bool      clicked = ImGui::InvisibleButton("##play_pause", ImVec2(diameter, diameter));
    const bool      hovered = ImGui::IsItemHovered();

    ImDrawList*  draw_list = ImGui::GetWindowDrawList();
    const ImVec2 center(pos.x + 0.5f * diameter, pos.y + 0.5f * diameter);
    const float  radius = 0.5f * diameter;
    // The rail's background colour with Orca's accent for the sign, as on the slider's handle. Hovering
    // tints the face with the accent, so the button reads as clickable.
    const ImU32 accent = ImGui::GetColorU32(ImGuiWrapper::COL_ORCA);
    draw_list->AddCircleFilled(center, radius, moves->rail_background_color(), 32);
    if (hovered)
        draw_list->AddCircleFilled(center, radius, ImGui::GetColorU32(ImVec4(ImGuiWrapper::COL_ORCA.x, ImGuiWrapper::COL_ORCA.y,
                                                                              ImGuiWrapper::COL_ORCA.z, 0.2f)), 32);

    const float s = 0.42f * radius; // half the sign's height
    if (is_playing()) {
        // Pause: two bars.
        const float bar = 0.32f * s * 2.0f;
        const float gap = 0.25f * s * 2.0f;
        draw_list->AddRectFilled(ImVec2(center.x - gap * 0.5f - bar, center.y - s), ImVec2(center.x - gap * 0.5f, center.y + s), accent);
        draw_list->AddRectFilled(ImVec2(center.x + gap * 0.5f, center.y - s), ImVec2(center.x + gap * 0.5f + bar, center.y + s), accent);
    } else {
        // Play: a triangle, nudged right so it looks centred.
        const float nudge = 0.15f * s;
        draw_list->AddTriangleFilled(ImVec2(center.x - 0.8f * s + nudge, center.y - s), ImVec2(center.x - 0.8f * s + nudge, center.y + s),
                                     ImVec2(center.x + s + nudge, center.y), accent);
    }
    return clicked;
}

void PathPreviewPlayer::render_menu(float scale)
{
    // The moves slider's own menu style (IMSlider::render_menu), so both read as one control.
    ImGuiWrapper::push_menu_style(scale);
    ImGui::PushStyleVar(ImGuiStyleVar_ChildRounding, 4.0f * scale);
    if (ImGui::BeginPopup(MenuPopupId, ImGuiWindowFlags_NoMove)) {
        using Mode    = PathPreviewPlayback::Mode;
        bool changed  = false;
        auto mode_item = [&](const std::string& label, Mode mode) {
            if (menu_choice(label, m_playback.mode() == mode)) {
                m_playback.set_mode(mode);
                changed = true;
            }
        };
        mode_item(_u8L("Play move by move"), Mode::Moves);
        mode_item(_u8L("Play layer by layer"), Mode::Layers);

        ImGui::Separator();
        if (begin_menu(_u8L_CONTEXT("Speed", "Toolpath playback").c_str())) {
            for (double speed : PathPreviewPlayback::speeds())
                if (menu_choice(speed_label(speed), m_playback.speed() == speed)) {
                    m_playback.set_speed(speed);
                    changed = true;
                }
            end_menu();
        }
        if (render_camera_menu())
            changed = true;

        if (changed)
            save_settings();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    ImGuiWrapper::pop_menu_style();
}

bool PathPreviewPlayer::render_camera_menu()
{
    if (!begin_menu(_u8L_CONTEXT("Camera", "Toolpath playback").c_str()))
        return false;

    bool changed = false;
    if (menu_choice(_u8L("Orbit around the print"), m_camera_motion.orbit)) {
        m_camera_motion.orbit = !m_camera_motion.orbit;
        changed               = true;
    }
    if (render_camera_speed_menu(_u8L("Orbit speed"), "##orbit_custom_speed", m_camera_motion.orbit_speed, m_camera_motion.orbit_custom,
                                 PathPreviewCameraMotion::orbit_preset, PathPreviewCameraMotion::MaxOrbitDegreesPerSecond))
        changed = true;

    ImGui::Separator();
    if (menu_choice(_u8L("Follow the current layer"), m_camera_motion.follow_layer)) {
        m_camera_motion.follow_layer = !m_camera_motion.follow_layer;
        changed                      = true;
    }

    // Tilting up and down rule each other out; choosing the one that is on turns it off.
    ImGui::Separator();
    auto tilt_item = [&](const std::string& label, Tilt tilt) {
        if (menu_choice(label, m_camera_motion.tilt == tilt)) {
            m_camera_motion.tilt = m_camera_motion.tilt == tilt ? Tilt::Off : tilt;
            changed              = true;
        }
    };
    tilt_item(_u8L("Raise the viewing angle"), Tilt::Up);
    tilt_item(_u8L("Lower the viewing angle"), Tilt::Down);
    if (render_camera_speed_menu(_u8L("Tilt speed"), "##tilt_custom_speed", m_camera_motion.tilt_speed, m_camera_motion.tilt_custom,
                                 PathPreviewCameraMotion::tilt_preset, PathPreviewCameraMotion::MaxTiltDegreesPerSecond))
        changed = true;

    ImGui::Separator();
    if (menu_choice(_u8L("Return the camera when stopped"), m_camera_motion.return_when_stopped)) {
        m_camera_motion.return_when_stopped = !m_camera_motion.return_when_stopped;
        changed                             = true;
    }

    end_menu();
    return changed;
}

bool PathPreviewPlayer::render_camera_speed_menu(
    const std::string& title, const char* slider_id, CameraSpeed& speed, double& custom, double (*preset)(CameraSpeed), double max)
{
    if (!begin_menu(title.c_str()))
        return false;

    bool changed = false;
    auto preset_item = [&](const std::string& label, CameraSpeed choice) {
        if (menu_choice(label, speed == choice)) {
            speed   = choice;
            changed = true;
        }
    };
    preset_item(_u8L_CONTEXT("Slow", "Camera speed"), CameraSpeed::Slow);
    preset_item(_u8L_CONTEXT("Normal", "Camera speed"), CameraSpeed::Normal);
    preset_item(_u8L_CONTEXT("Fast", "Camera speed"), CameraSpeed::Fast);
    preset_item(_u8L_CONTEXT("Custom", "Camera speed"), CameraSpeed::Custom);

    // The custom rate, in degrees per second at 1x. Setting it chooses it. It starts from the speed in use, so
    // the first change is a nudge from what the user sees rather than a jump.
    float value = float(speed == CameraSpeed::Custom ? custom : preset(speed));
    ImGui::SetNextItemWidth(8.0f * ImGui::GetFontSize());
    if (wxGetApp().imgui()->slider_float(slider_id, &value, float(PathPreviewCameraMotion::MinCustomDegreesPerSecond), float(max),
                                         "%.1f\u00b0/s")) {
        speed   = CameraSpeed::Custom;
        custom  = value;
        changed = true;
    }

    end_menu();
    return changed;
}

void PathPreviewPlayer::move_camera(double dt)
{
    if (!m_camera_motion.any())
        return;
    // The plater's camera is the one the canvases draw with. This runs after the step has moved the sliders,
    // so the layer is the one now shown, and the canvas already redraws for them.
    Camera& camera = wxGetApp().plater()->get_camera();

    PathPreviewCameraMotion::Input in;
    in.dt             = dt;
    in.playback_speed = m_playback.speed();
    in.zenith         = camera.get_zenit();
    in.layer_z        = m_canvas.get_gcode_viewer().get_layers_slider()->GetHigherValueD();
    if (!m_followed_z)
        m_followed_z = in.layer_z;
    in.followed_z                            = *m_followed_z;
    const PathPreviewCameraMotion::Step step = m_camera_motion.step(in);
    *m_followed_z += step.target_dz;

    camera.rotate_on_sphere(step.azimuth, step.zenith, true);
    if (step.target_dz != 0.0)
        camera.set_target(camera.get_target() + Vec3d(0.0, 0.0, step.target_dz));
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
    // Every stop, paused or at the end, clears the camera's follow anchor, so the next play follows from the
    // layer it starts on.
    m_followed_z.reset();
    if (m_camera_before_play) {
        wxGetApp().plater()->get_camera().load_camera_view(*m_camera_before_play);
        m_camera_before_play.reset();
        m_canvas.set_as_dirty();
        m_canvas.request_extra_frame();
    }
}

} // namespace GUI
} // namespace Slic3r
