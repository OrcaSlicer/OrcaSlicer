#include "PreviewTimeline.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/CustomGCode.hpp"

#include "CanvasUi/Context.hpp"
#include "CanvasUi/DockedBar.hpp"
#include "CanvasUi/Input.hpp"
#include "CanvasUi/Metrics.hpp"
#include "CanvasUi/Paint.hpp"
#include "CanvasUi/Theme.hpp"
#include "CanvasUi/Types.hpp"
#include "PreviewTimelineParts.hpp"
#include "Shortcuts.hpp"
#include "TimelineModel.hpp"

namespace Slic3r {
namespace GUI {

using namespace timeline_parts;

namespace {

constexpr double MOST_ZOOMED_SECONDS = 2.0;
constexpr double FIRST_LAYERS_ACROSS = 6.0;

} // namespace

void PreviewTimeline::set_moves(TimelineMoves moves)
{
    const size_t old_moves = m_model.moves_count();
    const size_t playhead  = m_position.playhead();
    const size_t in        = m_position.in_layer();
    if (m_model.empty())
        m_previous_anchor.reset();
    else {
        m_previous_anchor = m_position.anchor(m_model);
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
    m_columns.clear();
    m_columns_size = CanvasUi::Size();
    m_playback.stop();
    m_requested = {};
    // The same moves again, as after a switch of the time mode, keep the playhead on its move; the Preview puts a new
    // result back by height later, in restore().
    if (old_moves != 0 && old_moves == m_model.moves_count()) {
        m_position.set_playhead(m_model, playhead);
        if (!m_position.single_layer())
            m_position.set_in_layer(m_model, in);
    } else {
        m_position.show_all(m_model);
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

void PreviewTimeline::set_range(size_t in, size_t playhead_layer)
{
    if (m_model.empty())
        return;
    const size_t last = m_model.layers_count() - 1;
    m_playback.stop();
    change_position([&] {
        m_position.set_playhead(m_model, m_model.layer_last_move(std::min(playhead_layer, last)));
        if (!m_position.single_layer())
            m_position.set_in_layer(m_model, std::min(in, last));
    });
}

void PreviewTimeline::restore(const TimelineAnchor& anchor)
{
    change_position([&] { m_position.restore(m_model, anchor); });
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

uint32_t PreviewTimeline::playhead_vertex() const { return m_model.empty() ? 0 : m_model.move_last_vertex(m_position.playhead()); }

size_t PreviewTimeline::playhead_move_in_layer() const
{
    return m_model.empty() ? 0 : m_position.playhead() - m_model.layer_first_move(playhead_layer()) + 1;
}

size_t PreviewTimeline::moves_in_playhead_layer() const
{
    if (m_model.empty())
        return 0;
    const size_t layer = playhead_layer();
    return m_model.layer_last_move(layer) - m_model.layer_first_move(layer) + 1;
}

void PreviewTimeline::position_changed(size_t old_layer, size_t old_in)
{
    if (old_layer != playhead_layer() || old_in != m_position.in_layer())
        m_layers_changed = true;
    m_move_changed = true;
}

void PreviewTimeline::set_playhead(size_t move)
{
    change_position([&] { m_position.set_playhead(m_model, move); });
}

void PreviewTimeline::step_moves(long steps)
{
    m_playback.stop();
    change_position([&] { m_position.step_moves(m_model, steps); });
}

void PreviewTimeline::step_layers(long steps)
{
    m_playback.stop();
    change_position([&] { m_position.step_layers(m_model, steps); });
}

void PreviewTimeline::to_layer_first_move()
{
    m_playback.stop();
    change_position([&] { m_position.to_layer_first_move(m_model); });
}

void PreviewTimeline::to_layer_last_move()
{
    m_playback.stop();
    change_position([&] { m_position.to_layer_last_move(m_model); });
}

void PreviewTimeline::jump(size_t move)
{
    m_playback.stop();
    set_playhead(move);
}

void PreviewTimeline::jump_to_vertex(uint32_t vertex)
{
    if (!m_model.empty())
        jump(m_model.move_of_vertex(vertex));
}

void PreviewTimeline::jump_to_layer(size_t layer)
{
    if (!m_model.empty())
        jump(m_model.layer_last_move(std::min(layer, m_model.layers_count() - 1)));
}

void PreviewTimeline::jump_to_move_in_layer(size_t move)
{
    if (!m_model.empty())
        jump(std::min(m_model.layer_first_move(playhead_layer()) + move, m_model.layer_last_move(playhead_layer())));
}

void PreviewTimeline::apply_range(size_t first, size_t last, bool one_layer)
{
    if (one_layer) {
        jump_to_layer(last);
        if (!single_layer())
            toggle_single_layer();
        return;
    }
    if (single_layer())
        toggle_single_layer();
    set_range(std::min(first, last), std::max(first, last));
}

void PreviewTimeline::show_whole_print()
{
    if (m_model.empty())
        return;
    m_playback.stop();
    change_position([&] {
        if (m_position.single_layer())
            m_position.set_single_layer(m_model, false);
        m_position.show_all(m_model);
    });
}

bool PreviewTimeline::handle_shortcut(Shortcut shortcut, bool faster)
{
    const long step = faster ? 5L : 1L;
    switch (shortcut) {
    case Shortcut::ToggleOneLayerMode: toggle_single_layer(); return true;
    case Shortcut::TimelinePlay: toggle_playback(); return true;
    case Shortcut::TimelineSetIn: set_in_here(); return true;
    case Shortcut::TimelineResetIn: reset_in(); return true;
    case Shortcut::GoToLayer: open_jump_to_layer(); return true;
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
    change_position([&] { m_position.set_single_layer(m_model, !m_position.single_layer()); });
}

void PreviewTimeline::set_in_here()
{
    if (m_model.empty())
        return;
    change_position([&] { m_position.set_in_layer(m_model, playhead_layer()); });
}

void PreviewTimeline::reset_in()
{
    if (m_model.empty())
        return;
    change_position([&] { m_position.reset_in_layer(m_model); });
}

void PreviewTimeline::toggle_playback()
{
    if (m_model.empty())
        return;
    if (m_playback.playing()) {
        m_playback.stop();
        return;
    }
    change_position([&] { m_playback.start(m_model, m_position); });
    m_playback_clock = false;
}

bool PreviewTimeline::take_settings_change() { return std::exchange(m_settings_changed, false); }

void PreviewTimeline::take_wheel(const Areas& a)
{
    if (!m_collapsed)
        if (const std::optional<CanvasUi::WheelSteps> wheel = CanvasUi::take_wheel(a.ribbon)) {
            const long step = long(wheel->steps) * (wheel->faster ? 5 : 1);
            if (wheel->zoom)
                zoom_by(std::pow(WHEEL_ZOOM_STEP, double(step)));
            else
                step_moves(step);
            return;
        }
    for (const CanvasUi::Rect& area : {a.overview, a.row})
        if (const std::optional<CanvasUi::WheelSteps> wheel = CanvasUi::take_wheel(area)) {
            step_layers(long(wheel->steps) * (wheel->faster ? 5 : 1));
            return;
        }
}

bool PreviewTimeline::groups_by_nozzle() const
{
    return std::any_of(m_filaments.begin(), m_filaments.end(), [](const TimelineFilament& f) { return f.nozzle != TimelineFilament::Nozzle::None; });
}

const TimelineFilament* PreviewTimeline::filament(uint8_t id) const
{
    const auto it = std::find_if(m_filaments.begin(), m_filaments.end(), [id](const TimelineFilament& f) { return f.id == id; });
    return it == m_filaments.end() ? nullptr : &*it;
}

float PreviewTimeline::tracks_height(const TimelineSizes& s) const
{
    if (!shows_filaments())
        return 0.f;
    return s.tracks_top + float(m_model.filaments().size()) * s.track_pitch + (groups_by_nozzle() ? s.nozzle_gap : 0.f);
}

float PreviewTimeline::height(float scale) const
{
    const CanvasUi::Metrics m(scale);
    const float tracks = tracks_height(TimelineSizes(m));
    return tracks + (m_collapsed ? m.whole_px(ROW_HEIGHT, OVERVIEW_MARKS, OVERVIEW_HEIGHT, BOTTOM_PADDING)
                                 : m.whole_px(ROW_HEIGHT, OVERVIEW_MARKS, OVERVIEW_HEIGHT, RIBBON_GAP, RIBBON_HEIGHT, BOTTOM_PADDING));
}

PreviewTimeline::Areas PreviewTimeline::areas(const CanvasUi::Rect& rect) const
{
    const TimelineSizes& s        = m_sizes;
    const float          pad      = s.side_pad;
    const float          marks    = s.overview_marks;
    const float          overview = marks + s.overview + tracks_height(s);
    Areas                a;
    a.bar      = rect;
    a.row      = {rect.left + pad, rect.top, rect.right - pad, rect.top + s.row};
    a.overview = {rect.left + pad, a.row.bottom, rect.right - pad, a.row.bottom + overview};
    // The squares of the filaments, and the letters of the nozzles, stand left of the tracks; the bars keep the same axis.
    const float gutter = !shows_filaments() ? 0.f : groups_by_nozzle() ? s.nozzle_gutter : s.gutter;
    a.bars    = {a.overview.left + gutter, a.overview.top + marks, a.overview.right, a.overview.top + marks + s.overview};
    a.tracks   = {a.bars.left, a.bars.bottom, a.overview.right, a.overview.bottom};
    if (!m_collapsed) {
        const float top = a.overview.bottom + s.ribbon_gap;
        a.ribbon        = {rect.left + pad, top, rect.right - pad, top + s.ribbon};
    }
    return a;
}

double PreviewTimeline::playhead_time() const
{
    if (m_model.empty())
        return 0.0;
    return m_playback.playing() ? std::min(m_playback.time(), m_model.total_time()) : m_model.move_end(m_position.playhead());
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
    RibbonScaleParams params;
    params.pixels_per_second = std::max(m_zoom, 1e-9);
    params.clip_min_width    = m_sizes.clip_min;
    params.move_min_width    = m_sizes.move_min;
    params.move_detail_width = m_sizes.move_detail;
    m_scale.build(m_model, params);
    m_scale_dirty = false;
}

void PreviewTimeline::render(const CanvasUi::Rect& rect)
{
    const CanvasUi::Context& context = ui();
    if (m_scale_factor != context.metrics().scale) {
        m_scale_factor = context.metrics().scale;
        m_sizes        = TimelineSizes(context.metrics());
        m_scale_dirty  = true;
    }
    m_areas = areas(rect);
    const float ribbon_width = m_collapsed ? m_areas.overview.width() : m_areas.ribbon.width();
    if (ribbon_width != m_ribbon_width) {
        m_ribbon_width = ribbon_width;
        m_scale_dirty  = true;
    }

    if (m_playback.playing()) {
        const double now = std::chrono::duration<double>(context.now().time_since_epoch()).count();
        if (m_playback_clock)
            change_position([&] { m_playback.advance(m_model, m_position, now - m_last_frame_time); });
        m_last_frame_time = now;
        m_playback_clock  = true;
        if (m_playback.playing())
            CanvasUi::Context::current()->request_frame();
    } else
        m_playback_clock = false;

    if (m_scale_dirty && !m_model.empty())
        rebuild_scale();

    {
        const CanvasUi::DockedBar bar("##preview_timeline", rect);
        if (!m_model.empty()) {
            draw_transport(m_areas);
            draw_overview(m_areas);
            if (!m_collapsed)
                draw_ribbon(m_areas);
            take_wheel(m_areas);
        }
    }
    if (m_model.empty())
        return;
    draw_marks_list();
    draw_mark_popover();
    draw_jump_popover();
    draw_range_popover();
    draw_add_mark_menu();
    draw_layer_menu();
    draw_overflow_menu();
}

void PreviewTimeline::draw_mark(const CanvasUi::Point& center, CustomGCode::Type type, const CanvasUi::Color& color, float radius,
                                const std::optional<CanvasUi::Color>& background) const
{
    CanvasUi::Painter::current().mark(center, mark_shape(type), color, radius, background.value_or(theme().card));
}

double PreviewTimeline::ribbon_offset() const { return m_scale.x_of_time(playhead_time()) - 0.5 * double(m_ribbon_width); }

} // namespace GUI
} // namespace Slic3r
