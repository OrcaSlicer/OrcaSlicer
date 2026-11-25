#include "PreviewTimeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>


#include "CanvasUi/Metrics.hpp"
#include "CanvasUi/Tokens.hpp"
#include "CanvasUi/Types.hpp"
#include "Shortcuts.hpp"
#include "TimelineModel.hpp"

namespace Slic3r {
namespace GUI {

namespace {

constexpr auto ROW_HEIGHT      = CanvasUi::space<40>();
constexpr auto OVERVIEW_HEIGHT = CanvasUi::space<54>();
constexpr auto RIBBON_GAP      = CanvasUi::space<4>();
constexpr auto RIBBON_HEIGHT   = CanvasUi::space<56>();
constexpr auto BOTTOM_PADDING  = CanvasUi::space<8>();

constexpr double MOST_ZOOMED_SECONDS = 2.0;
constexpr double FIRST_LAYERS_ACROSS = 6.0;

} // namespace

void PreviewTimeline::set_moves(TimelineMoves moves)
{
    const size_t old_moves = m_model.moves_count();
    const size_t playhead  = m_cursor.playhead();
    const size_t in        = m_cursor.in_layer();
    if (m_model.empty())
        m_previous_anchor.reset();
    else {
        m_previous_anchor = m_cursor.anchor(m_model);
        m_previous_top_z  = m_model.layer_z(m_model.layers_count() - 1);
    }
    m_model.set(std::move(moves));
    m_restored = false;
    m_z_max     = 0.f;
    m_moves_max = 0;
    for (size_t l = 0; l < m_model.layers_count(); ++l) {
        m_z_max     = std::max(m_z_max, m_model.layer_z(l));
        m_moves_max = std::max(m_moves_max, m_model.layer_last_move(l) - m_model.layer_first_move(l) + 1);
    }
    m_profile.clear();
    m_profile_size = CanvasUi::Size();
    m_playback.stop();
    m_mark_requested = m_go_to_layer_requested = m_menu_requested = m_filaments_requested = false;
    // The same moves again, as after a switch of the time mode, keep the playhead on its move; the Preview puts a new
    // result back by height later, in restore().
    if (old_moves != 0 && old_moves == m_model.moves_count()) {
        m_cursor.set_playhead(m_model, playhead);
        if (!m_cursor.single_layer())
            m_cursor.set_in_layer(m_model, in);
    } else {
        m_cursor.show_all(m_model);
        m_zoom = 0.0;
    }
    m_scale_dirty    = true;
    m_layers_changed = true;
    m_move_changed   = true;
}

double PreviewTimeline::layer_z(size_t layer) const
{
    if (layer < m_marks.layers_count())
        return m_marks.layer_z(layer);
    return layer < m_model.layers_count() ? double(m_model.layer_z(layer)) : 0.0;
}

void PreviewTimeline::set_span(size_t in, size_t playhead_layer)
{
    if (m_model.empty())
        return;
    const size_t last = m_model.layers_count() - 1;
    change_cursor([&] {
        m_cursor.set_playhead(m_model, m_model.layer_last_move(std::min(playhead_layer, last)));
        if (!m_cursor.single_layer())
            m_cursor.set_in_layer(m_model, std::min(in, last));
    });
}

void PreviewTimeline::restore(const TimelineAnchor& anchor)
{
    change_cursor([&] { m_cursor.restore(m_model, anchor); });
    m_restored = true;
}

std::optional<TimelineAnchor> PreviewTimeline::previous_anchor() const
{
    if (!m_restored)
        return m_previous_anchor;
    return m_model.empty() ? std::nullopt : std::make_optional(anchor());
}

float PreviewTimeline::previous_top_z() const
{
    return m_restored && !m_model.empty() ? m_model.layer_z(m_model.layers_count() - 1) : m_previous_top_z;
}

bool PreviewTimeline::take_layers_change() { return std::exchange(m_layers_changed, false); }

bool PreviewTimeline::take_move_change() { return std::exchange(m_move_changed, false); }

uint32_t PreviewTimeline::playhead_vertex() const { return m_model.empty() ? 0 : m_model.move_last_vertex(m_cursor.playhead()); }

size_t PreviewTimeline::playhead_move_in_layer() const
{
    return m_model.empty() ? 0 : m_cursor.playhead() - m_model.layer_first_move(playhead_layer()) + 1;
}

size_t PreviewTimeline::moves_in_playhead_layer() const
{
    if (m_model.empty())
        return 0;
    const size_t layer = playhead_layer();
    return m_model.layer_last_move(layer) - m_model.layer_first_move(layer) + 1;
}

void PreviewTimeline::cursor_changed(size_t old_layer, size_t old_in)
{
    if (old_layer != playhead_layer() || old_in != m_cursor.in_layer())
        m_layers_changed = true;
    m_move_changed = true;
}

void PreviewTimeline::set_playhead(size_t move)
{
    change_cursor([&] { m_cursor.set_playhead(m_model, move); });
}

void PreviewTimeline::step_moves(long steps)
{
    m_playback.stop();
    change_cursor([&] { m_cursor.step_moves(m_model, steps); });
}

void PreviewTimeline::step_layers(long steps)
{
    m_playback.stop();
    change_cursor([&] { m_cursor.step_layers(m_model, steps); });
}

void PreviewTimeline::to_layer_first_move()
{
    m_playback.stop();
    change_cursor([&] { m_cursor.to_layer_first_move(m_model); });
}

void PreviewTimeline::to_layer_last_move()
{
    m_playback.stop();
    change_cursor([&] { m_cursor.to_layer_last_move(m_model); });
}

void PreviewTimeline::jump_to_vertex(uint32_t vertex)
{
    m_playback.stop();
    if (!m_model.empty())
        set_playhead(m_model.move_of_vertex(vertex));
}

void PreviewTimeline::jump_to_layer(size_t layer)
{
    m_playback.stop();
    if (!m_model.empty())
        set_playhead(m_model.layer_last_move(std::min(layer, m_model.layers_count() - 1)));
}

bool PreviewTimeline::handle_shortcut(Shortcut shortcut, bool faster)
{
    const long step = faster ? 5L : 1L;
    switch (shortcut) {
    case Shortcut::ToggleOneLayerMode: toggle_single_layer(); return true;
    case Shortcut::TimelinePlay: toggle_playback(); return true;
    case Shortcut::TimelineSetStart: set_in_here(); return true;
    case Shortcut::TimelineResetStart: reset_in(); return true;
    case Shortcut::GoToLayer: open_go_to_layer(); return true;
    case Shortcut::LayerSliderUp: step_layers(step); return true;
    case Shortcut::LayerSliderDown: step_layers(-step); return true;
    case Shortcut::MovesSliderLeft: step_moves(-step); return true;
    case Shortcut::MovesSliderRight: step_moves(step); return true;
    case Shortcut::MovesSliderStart: to_layer_first_move(); return true;
    case Shortcut::MovesSliderEnd: to_layer_last_move(); return true;
    default: return false;
    }
}

void PreviewTimeline::zoom_by(double factor)
{
    m_zoom        = std::clamp(m_zoom * factor, zoom_min(), zoom_max());
    m_scale_dirty = true;
}

void PreviewTimeline::toggle_snap()
{
    m_snap             = !m_snap;
    m_settings_changed = true;
}

void PreviewTimeline::toggle_single_layer()
{
    if (m_model.empty())
        return;
    change_cursor([&] { m_cursor.set_single_layer(m_model, !m_cursor.single_layer()); });
}

void PreviewTimeline::set_in_here()
{
    if (m_model.empty())
        return;
    change_cursor([&] { m_cursor.set_in_layer(m_model, playhead_layer()); });
}

void PreviewTimeline::reset_in()
{
    if (m_model.empty())
        return;
    change_cursor([&] { m_cursor.reset_in_layer(m_model); });
}

void PreviewTimeline::toggle_playback()
{
    if (m_model.empty())
        return;
    if (m_playback.playing()) {
        m_playback.stop();
        return;
    }
    change_cursor([&] { m_playback.start(m_model, m_cursor); });
    m_playback_clock = false;
}

bool PreviewTimeline::take_settings_change() { return std::exchange(m_settings_changed, false); }

bool PreviewTimeline::on_wheel(const CanvasUi::Point& pos, float steps, bool faster, bool zoom)
{
    if (m_model.empty() || steps == 0.f)
        return false;
    const long step = long(steps > 0.f ? 1 : -1) * (faster ? 5 : 1);
    if (m_areas.ribbon.contains(pos) && !m_collapsed) {
        if (zoom) {
            zoom_by(std::pow(WHEEL_ZOOM_STEP, double(step)));
        } else
            step_moves(step);
        return true;
    }
    if (m_areas.overview.contains(pos) || m_areas.row.contains(pos)) {
        step_layers(step);
        return true;
    }
    return false;
}

float PreviewTimeline::height(float scale) const
{
    const CanvasUi::Metrics m(scale);
    return m_collapsed ? m.whole_px(ROW_HEIGHT, OVERVIEW_HEIGHT, BOTTOM_PADDING)
                       : m.whole_px(ROW_HEIGHT, OVERVIEW_HEIGHT, RIBBON_GAP, RIBBON_HEIGHT, BOTTOM_PADDING);
}

PreviewTimeline::Areas PreviewTimeline::areas(const CanvasUi::Rect& rect) const
{
    const CanvasUi::Metrics m(m_scale_factor);
    const float             pad      = m.px(CanvasUi::space<8>());
    const float             row      = m.whole_px(ROW_HEIGHT);
    const float             overview = m.whole_px(OVERVIEW_HEIGHT);
    const float             marks    = m.whole_px(CanvasUi::space<14>());
    const float             ruler    = m.whole_px(CanvasUi::space<16>());
    Areas                   a;
    a.bar      = rect;
    a.row      = {rect.left + pad, rect.top, rect.right - pad, rect.top + row};
    a.overview = {rect.left + pad, a.row.bottom, rect.right - pad, a.row.bottom + overview};
    a.curve    = {a.overview.left, a.overview.top + marks, a.overview.right, a.overview.bottom - ruler};
    if (!m_collapsed) {
        const float top = a.overview.bottom + m.whole_px(RIBBON_GAP);
        a.ribbon        = {rect.left + pad, top, rect.right - pad, top + m.whole_px(RIBBON_HEIGHT)};
    }
    return a;
}

double PreviewTimeline::playhead_time() const
{
    if (m_model.empty())
        return 0.0;
    return m_playback.playing() ? std::min(m_playback.time(), m_model.total_time()) : m_model.move_end(m_cursor.playhead());
}

double PreviewTimeline::zoom_min() const
{
    return m_model.total_time() > 0.0 && m_ribbon_width > 0.f ? double(m_ribbon_width) / m_model.total_time() : 1.0;
}

double PreviewTimeline::zoom_max() const { return std::max(zoom_min() * 4.0, double(m_ribbon_width) / MOST_ZOOMED_SECONDS); }

float PreviewTimeline::zoom_fraction() const
{
    const double lo = std::log(zoom_min()), hi = std::log(zoom_max());
    return hi > lo ? float((std::log(std::max(m_zoom, zoom_min())) - lo) / (hi - lo)) : 0.f;
}

void PreviewTimeline::set_zoom_fraction(float fraction)
{
    const double lo = std::log(zoom_min()), hi = std::log(zoom_max());
    m_zoom          = std::exp(lo + double(std::clamp(fraction, 0.f, 1.f)) * (hi - lo));
    m_scale_dirty   = true;
}

void PreviewTimeline::fit_layer()
{
    if (m_model.empty() || m_ribbon_width <= 0.f)
        return;
    const size_t layer    = playhead_layer();
    const double duration = m_model.layer_end(layer) - m_model.layer_start(layer);
    m_zoom        = std::clamp(duration > 0.0 ? 0.9 * double(m_ribbon_width) / duration : zoom_max(), zoom_min(), zoom_max());
    m_scale_dirty = true;
}

void PreviewTimeline::rebuild_scale()
{
    if (m_zoom <= 0.0 && m_model.layers_count() > 0 && m_ribbon_width > 0.f) {
        const double average = m_model.total_time() / double(m_model.layers_count());
        m_zoom = average > 0.0 ? double(m_ribbon_width) / (FIRST_LAYERS_ACROSS * average) : 1.0;
        m_zoom = std::clamp(m_zoom, zoom_min(), zoom_max());
    }
    const CanvasUi::Metrics m(m_scale_factor);
    RibbonScaleParams       params;
    params.pixels_per_second = std::max(m_zoom, 1e-9);
    params.clip_min_width    = m.px(CanvasUi::space<28>());
    params.move_min_width    = m.px(CanvasUi::space<4>());
    params.move_detail_width = m.px(CanvasUi::space<2>());
    m_scale.build(m_model, params);
    m_scale_dirty = false;
}

double PreviewTimeline::ribbon_offset() const { return m_scale.x_of_time(playhead_time()) - 0.5 * double(m_ribbon_width); }

} // namespace GUI
} // namespace Slic3r
