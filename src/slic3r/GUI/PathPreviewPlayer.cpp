#include "PathPreviewPlayer.hpp"

#include "GCodeViewer.hpp"
#include "GLCanvas3D.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "IMSlider.hpp"
#include "ImGuiWrapper.hpp"
#include "libslic3r/AppConfig.hpp"

#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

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

constexpr const char* MenuPopupId = "path_preview_player_menu";

// App config keys and the values the mode is saved as.
constexpr const char* SpeedKey   = "path_preview_speed";
constexpr const char* ModeKey    = "path_preview_mode";
constexpr const char* ModeMoves  = "moves";
constexpr const char* ModeLayers = "layers";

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
bool menu_choice(const std::string& label, bool current)
{
    bool       hovered = false;
    const bool clicked = menu_item_with_icon(label.c_str(), "", ImVec2(0, 0), 0, false, true, &hovered);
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
}

void PathPreviewPlayer::save_settings() const
{
    AppConfig* config = wxGetApp().app_config;
    if (config == nullptr)
        return;
    config->set(ModeKey, m_playback.mode() == PathPreviewPlayback::Mode::Layers ? ModeLayers : ModeMoves);
    config->set(SpeedKey, speed_label(m_playback.speed()));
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
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);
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

        if (changed)
            save_settings();
        ImGui::EndPopup();
    }
    ImGui::PopStyleVar();
    ImGuiWrapper::pop_menu_style();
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
