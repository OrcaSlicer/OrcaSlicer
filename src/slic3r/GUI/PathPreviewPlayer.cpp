#include "PathPreviewPlayer.hpp"

#include "GCodeViewer.hpp"
#include "GLCanvas3D.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "IMSlider.hpp"
#include "ImGuiWrapper.hpp"

#include <imgui/imgui.h>

#include <algorithm>
#include <cmath>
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

void PathPreviewPlayer::render()
{
    const IMSlider* moves     = m_canvas.get_gcode_viewer().get_moves_slider();
    const ImVec2    rail_min  = moves->rail_min();
    const ImVec2    rail_max  = moves->rail_max();
    const float     rail_high = rail_max.y - rail_min.y;
    // Nothing to line up with until the moves slider has been drawn once.
    if (rail_high <= 0.0f)
        return;

    const float diameter = ButtonToRail * rail_high;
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
    if (ImGui::IsItemHovered())
        slider_tooltip(is_playing() ? _u8L("Pause") : _u8L("Play toolpaths"), moves->m_scale);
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
