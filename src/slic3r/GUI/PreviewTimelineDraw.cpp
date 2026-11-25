#include "PreviewTimeline.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/CustomGCode.hpp"

#include "CanvasUi/Availability.hpp"
#include "CanvasUi/Button.hpp"
#include "CanvasUi/Context.hpp"
#include "CanvasUi/DockedBar.hpp"
#include "CanvasUi/Font.hpp"
#include "CanvasUi/FontMeasure.hpp"
#include "CanvasUi/Icons.hpp"
#include "CanvasUi/Input.hpp"
#include "CanvasUi/Layout.hpp"
#include "CanvasUi/Measure.hpp"
#include "CanvasUi/Menu.hpp"
#include "CanvasUi/MenuPopup.hpp"
#include "CanvasUi/Metrics.hpp"
#include "CanvasUi/NumberField.hpp"
#include "CanvasUi/Paint.hpp"
#include "CanvasUi/Popover.hpp"
#include "CanvasUi/Select.hpp"
#include "CanvasUi/Slider.hpp"
#include "CanvasUi/Swatch.hpp"
#include "CanvasUi/TextArea.hpp"
#include "CanvasUi/Theme.hpp"
#include "CanvasUi/Tokens.hpp"
#include "CanvasUi/Tooltip.hpp"
#include "CanvasUi/Types.hpp"
#include "CanvasUi/Zone.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "LegendText.hpp"
#include "PreviewMarks.hpp"
#include "PreviewPanelParts.hpp"
#include "PreviewTimelineParts.hpp"
#include "Shortcuts.hpp"
#include "TickCode.hpp"
#include "TimelineMarks.hpp"
#include "TimelineModel.hpp"
#include "format.hpp"

namespace Slic3r {
namespace GUI {

using namespace CustomGCode;

using namespace timeline_parts;

void PreviewTimeline::render(const CanvasUi::Rect& rect)
{
    const CanvasUi::Context& context = ui();
    if (m_scale_factor != context.metrics().scale) {
        m_scale_factor = context.metrics().scale;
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
        if (m_playback_clock) {
            change_cursor([&] { m_playback.advance(m_model, m_cursor, now - m_last_frame_time); });
        }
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
        }
    }
    if (m_model.empty())
        return;
    draw_marks_list();
    draw_mark_popover();
    draw_go_to_layer();
    draw_range_popover();
    draw_add_mark_menu();
    draw_layer_menu();
    draw_filament_menu();
    draw_overflow_menu();
}

void PreviewTimeline::draw_speed_menu(const CanvasUi::Rect& anchor)
{
    const std::optional<int> picked = CanvasUi::menu_popup("##timeline_speed", CanvasUi::Positioner::below(anchor, metrics().popup_side_offset),
                                                           [this]() {
                                                               std::vector<CanvasUi::MenuItem> items;
                                                               for (size_t i = 0; i < std::size(SPEEDS); ++i)
                                                                   items.push_back(CanvasUi::MenuItem::radio_item(int(i), speed_label(SPEEDS[i]),
                                                                                                                  m_playback.speed() == SPEEDS[i]));
                                                               return items;
                                                           });
    if (picked)
        m_playback.set_speed(SPEEDS[size_t(*picked)]);
}

void PreviewTimeline::draw_overview(const Areas& a)
{
    const CanvasUi::Theme&   t     = theme();
    const CanvasUi::Metrics& m     = metrics();
    const CanvasUi::Painter  paint = CanvasUi::Painter::current();
    const CanvasUi::Rect&    c     = a.curve;
    const double             total = m_model.total_time();
    if (total <= 0.0 || c.width() <= 0.f)
        return;
    const auto   x_of  = [&](double time) { return c.left + float(time / total) * c.width(); };
    const size_t in    = m_cursor.in_layer();
    const size_t layer = playhead_layer();
    const double now   = playhead_time();
    // A range swept over the overview shows where it will be, the bracket and the playhead at its ends, until the button goes up.
    const bool sweeping  = m_drag == Drag::Range && m_drag_moved;
    size_t     band_from = in, band_to = layer;
    if (sweeping) {
        const size_t here = m_model.layer_of(m_model.move_at_time(std::clamp(double(CanvasUi::pointer().pos.x - c.left) / double(c.width()) * total, 0.0, total)));
        band_from         = std::min(m_range_drag_start, here);
        band_to           = std::max(m_range_drag_start, here);
    }
    const float band_left  = std::round(x_of(m_model.layer_start(band_from)));
    const float band_right = std::round(x_of(sweeping ? m_model.layer_end(band_to) : now));
    paint.fill_rect(CanvasUi::Rect(band_left, c.top, std::max(band_left + 1.f, band_right), c.bottom), CanvasUi::faded(t.primary, 0.10f));

    if (m_profile_size.width != c.width() || m_profile_size.height != c.height()) {
        m_profile_size    = CanvasUi::Size(c.width(), c.height());
        m_profile         = m_model.profile(size_t(std::max(0.f, std::ceil(c.width()))));
        m_profile_longest = 0.0;
        for (const TimelineProfileColumn& column : m_profile)
            m_profile_longest = std::max(m_profile_longest, column.longest);
    }
    // A bar per column, as high as the longest layer under it, at 3:1 to what is behind it; in the range shown, the bars take the
    // primary colour, which is why the band is fainter than the selection. Columns of one height and one state are drawn as one
    // rectangle.
    const float room     = c.height() - m.px(CanvasUi::space<4>());
    const auto  bar_h    = [&](const TimelineProfileColumn& column) {
        return m_profile_longest > 0.0 ? std::max(1.f, std::round(float(column.longest / m_profile_longest) * room)) : 1.f;
    };
    const auto  in_band  = [&](const TimelineProfileColumn& column) { return column.layer >= band_from && column.layer <= band_to; };
    {
        const CanvasUi::Painter::SharpFills sharp(paint);
        size_t start = 0;
        for (size_t i = 1; i <= m_profile.size(); ++i) {
            const TimelineProfileColumn& first = m_profile[start];
            if (i < m_profile.size() && bar_h(m_profile[i]) == bar_h(first) && in_band(m_profile[i]) == in_band(first))
                continue;
            paint.fill_rect(CanvasUi::Rect(c.left + float(start), c.bottom - bar_h(first), std::min(c.right, c.left + float(i)), c.bottom),
                            in_band(first) ? t.primary : CanvasUi::faded(t.muted_foreground, 0.75f));
            start = i;
        }
    }
    if (m_z_max > 0.f && !m_profile.empty()) {
        std::vector<CanvasUi::Point> line;
        line.reserve(m_profile.size());
        for (size_t i = 0; i < m_profile.size(); ++i)
            line.emplace_back(c.left + float(i) + 0.5f, c.bottom - m_model.layer_z(m_profile[i].layer) / m_z_max * room);
        paint.polyline(line, CanvasUi::faded(t.foreground, 0.7f), m.px(CanvasUi::Stroke::md), false);
    }
    paint.line(CanvasUi::Point(c.left, c.bottom), CanvasUi::Point(c.right, c.bottom), t.border, m.outline);

    // The ruler stands inside the bars, its labels on a patch of the card so that they read over them.
    const CanvasUi::Font font = ui().caption_font();
    for (const double tick : time_ruler_ticks(total, c.width(), m.px(CanvasUi::space<80>()))) {
        if (tick <= 0.0)
            continue;
        const float x     = std::round(x_of(tick));
        const auto  label = ruler_label(tick);
        const float lx    = x + m.px(CanvasUi::space<2>());
        const float ly    = c.bottom - font.size() - m.px(CanvasUi::space<2>());
        paint.line(CanvasUi::Point(x, c.bottom - m.px(CanvasUi::space<6>())), CanvasUi::Point(x, c.bottom), t.muted_foreground, m.outline);
        paint.fill_rect(CanvasUi::Rect(lx - m.px(CanvasUi::space<1>()), ly, lx + font.width(label) + m.px(CanvasUi::space<1>()), ly + font.size()),
                        t.card, m.px(CanvasUi::Radius::sm));
        paint.text(font, CanvasUi::Point(lx, ly), t.muted_foreground, label);
    }

    const float bracket_x = band_left;
    const float stroke    = m.px(CanvasUi::Stroke::md);
    const float arm       = m.px(CanvasUi::space<4>());
    paint.line(CanvasUi::Point(bracket_x, c.top), CanvasUi::Point(bracket_x, c.bottom), t.primary_strong, stroke);
    paint.line(CanvasUi::Point(bracket_x, c.top), CanvasUi::Point(bracket_x + arm, c.top), t.primary_strong, stroke);
    paint.line(CanvasUi::Point(bracket_x, c.bottom), CanvasUi::Point(bracket_x + arm, c.bottom), t.primary_strong, stroke);

    // The tracks first, so that the playhead runs over them down to the last one.
    const float play_x   = band_right;
    const float play_end = shows_filaments() ? draw_tracks(a) : c.bottom;
    const float play_w   = m.whole_px(CanvasUi::space<2>());
    paint.fill_rect(CanvasUi::Rect(play_x - std::round(0.5f * play_w), c.top, play_x - std::round(0.5f * play_w) + play_w, play_end), t.primary_strong);
    paint.fill_rect(CanvasUi::Rect(play_x - arm, c.top - arm, play_x + arm, c.top + play_w), t.primary_strong, m.px(CanvasUi::Radius::sm));

    std::vector<std::set<TickCode>::const_iterator> ticks;
    std::vector<float>                              positions;
    for (auto it = m_marks.all().begin(); it != m_marks.all().end(); ++it) {
        if (size_t(it->tick) >= m_model.layers_count())
            break;
        ticks.push_back(it);
        positions.push_back(x_of(m_model.layer_start(size_t(it->tick))));
    }
    const float marks_y = std::round(0.5f * (a.overview.top + c.top));
    const float radius  = m.px(CanvasUi::space<4>());
    const float badge   = 2.f * std::round(0.5f * m.px(CanvasUi::space<14>()));
    const float target  = m.px(CanvasUi::space<24>());
    for (const TickGroup& group : group_ticks_by_position(positions, badge + m.px(CanvasUi::space<2>()))) {
        const float          x    = std::round(group.pos);
        // As tall as it is wide: the band of the marks, and the top of the bars under it.
        const CanvasUi::Rect area(x - 0.5f * target, a.overview.top, x + 0.5f * target, a.overview.top + target);
        CanvasUi::ScopedId     scope(int(group.first));
        const CanvasUi::ZoneState z = CanvasUi::zone("##mark", area, group.count == 1 ? CanvasUi::Cursor::Pointer : CanvasUi::Cursor::Default);
        const CanvasUi::Color line_color = group.count == 1 ? m_marks.color(ticks[group.first]) : t.muted_foreground;
        paint.line(CanvasUi::Point(x, marks_y + 0.5f * badge), CanvasUi::Point(x, c.bottom), CanvasUi::faded(line_color, 0.45f), m.outline);
        if (group.count == 1) {
            const auto it = ticks[group.first];
            if (z.held || z.hovered)
                paint.fill_rect(CanvasUi::Rect(x - 0.5f * badge, marks_y - 0.5f * badge, x + 0.5f * badge, marks_y + 0.5f * badge),
                                z.held ? t.selection : t.accent, m.px(CanvasUi::Radius::sm));
            draw_mark_glyph(CanvasUi::Point(x, marks_y), it->type, m_marks.color(it), radius);
        } else {
            const std::string count = std::to_string(group.count);
            const float       w     = std::max(badge, 2.f * std::round(0.5f * (font.width(count) + m.px(CanvasUi::space<8>()))));
            const CanvasUi::Rect pill(x - 0.5f * w, marks_y - 0.5f * badge, x + 0.5f * w, marks_y + 0.5f * badge);
            paint.fill_rect(pill, t.tooltip, m.px(CanvasUi::Radius::sm));
            paint.text(font, CanvasUi::Point(x - 0.5f * font.width(count), marks_y - 0.5f * font.size()), t.tooltip_foreground, count);
        }
        if (z.hovered && !m_list_open) {
            m_list_layers.clear();
            for (size_t i = group.first; i < group.first + group.count; ++i)
                m_list_layers.push_back(size_t(ticks[i]->tick));
            m_list_anchor = area;
            if (group.count > 1)
                m_list_requested = true;
            else {
                const auto        it  = ticks[group.first];
                const std::string tip = format(_u8L("%1% · Layer %2% · %3%"), mark_type_name(it->type), it->tick + 1,
                                               legend_time(float(m_model.layer_start(size_t(it->tick))), translated_legend_units()));
                const std::string code = trimmed(it->type == Custom ? it->extra : m_marks.gcode(it->type));
                CanvasUi::tooltip_for("##mark_tip", code.empty() ? tip : tip + "\n" + code);
            }
        }
        if (z.released && group.count == 1) {
            const size_t mark = size_t(ticks[group.first]->tick);
            jump_to_layer(mark);
            open_mark(mark, CanvasUi::Point(x, a.bar.top));
        }
    }
    draw_overview_input(a, bracket_x, play_x);
}

// The bracket and the playhead drag; a click elsewhere jumps, a sweep elsewhere picks the range of layers it covers.
void PreviewTimeline::draw_overview_input(const Areas& a, float bracket_x, float play_x)
{
    const CanvasUi::Theme&   t     = theme();
    const CanvasUi::Metrics& m     = metrics();
    const CanvasUi::Painter  paint = CanvasUi::Painter::current();
    const CanvasUi::Rect&    c     = a.curve;
    const double             total = m_model.total_time();
    const auto               t_of  = [&](float x) { return std::clamp(double(x - c.left) / double(c.width()) * total, 0.0, total); };
    const float              target = m.px(CanvasUi::space<24>());
    const CanvasUi::Pointer  mouse  = CanvasUi::pointer();

    const CanvasUi::ZoneState bracket =
        CanvasUi::zone("##bracket", CanvasUi::Rect(bracket_x - 0.5f * target, c.top, bracket_x + 0.5f * target, c.bottom), CanvasUi::Cursor::ResizeHorizontal);
    if (bracket.hovered && m_drag == Drag::None)
        CanvasUi::tooltip_for("##bracket_tip", _u8L("Start of the shown layers"), key(Shortcut::TimelineSetStart));
    if (bracket.pressed)
        m_drag = Drag::Bracket;
    const CanvasUi::ZoneState playhead = CanvasUi::zone("##overview_playhead", CanvasUi::Rect(play_x - 0.5f * target, c.top - m.px(CanvasUi::space<4>()),
                                                                                              play_x + 0.5f * target, a.overview.bottom),
                                                        CanvasUi::Cursor::ResizeHorizontal);
    if (playhead.pressed && m_drag == Drag::None) {
        m_drag = Drag::Overview;
        m_playback.stop();
    }

    const CanvasUi::ZoneState z = CanvasUi::zone("##overview", CanvasUi::Rect(c.left, c.top, c.right, a.overview.bottom), CanvasUi::Cursor::ResizeHorizontal);
    if (z.pressed && m_drag == Drag::None) {
        m_drag             = Drag::Range;
        m_drag_start_x     = mouse.pos.x;
        m_drag_moved       = false;
        m_range_drag_start = m_model.layer_of(m_model.move_at_time(t_of(mouse.pos.x)));
    }
    if (m_drag == Drag::Range && mouse.held) {
        if (std::abs(mouse.pos.x - m_drag_start_x) >= m.px(CanvasUi::space<4>()))
            m_drag_moved = true;
        if (m_drag_moved) {
            const size_t here = m_model.layer_of(m_model.move_at_time(t_of(mouse.pos.x)));
            const size_t lo = std::min(m_range_drag_start, here), hi = std::max(m_range_drag_start, here);
            const auto   units = translated_legend_units();
            // TRN While a range is swept over the overview of the preview timeline: the layers it covers and when they print.
            CanvasUi::tooltip_for("##range_sweep_tip", format(_u8L("Layers %1%–%2% · %3% → %4%"), lo + 1, hi + 1,
                                                              legend_time(float(m_model.layer_start(lo)), units),
                                                              legend_time(float(m_model.layer_end(hi)), units)));
            CanvasUi::Context::current()->request_frame();
        }
    }
    if (m_drag == Drag::Range && !mouse.held) {
        if (m_drag_moved) {
            const size_t here = m_model.layer_of(m_model.move_at_time(t_of(mouse.pos.x)));
            m_playback.stop();
            if (single_layer())
                toggle_single_layer();
            set_span(std::min(m_range_drag_start, here), std::max(m_range_drag_start, here));
        } else {
            m_playback.stop();
            const size_t move = m_model.move_at_time(t_of(mouse.pos.x));
            set_playhead(m_snap ? m_model.layer_last_move(m_model.layer_of(move)) : move);
        }
        m_drag = Drag::None;
    }
    if (m_drag == Drag::Overview && mouse.held) {
        const size_t move = m_model.move_at_time(t_of(mouse.pos.x));
        set_playhead(m_snap ? m_model.layer_last_move(m_model.layer_of(move)) : move);
    }
    if (m_drag == Drag::Bracket && mouse.held) {
        const size_t move   = m_model.move_at_time(t_of(mouse.pos.x));
        size_t       target_layer = m_model.layer_of(move);
        if (!m_snap && target_layer + 1 < m_model.layers_count() &&
            t_of(mouse.pos.x) > 0.5 * (m_model.layer_start(target_layer) + m_model.layer_end(target_layer)))
            ++target_layer;
        change_cursor([&] { m_cursor.set_in_layer(m_model, target_layer); });
    }
    if (z.hovered && m_drag == Drag::None && !bracket.hovered && !playhead.hovered) {
        const double time = t_of(mouse.pos.x);
        const size_t l    = m_model.layer_of(m_model.move_at_time(time));
        paint.line(CanvasUi::Point(mouse.pos.x, c.top), CanvasUi::Point(mouse.pos.x, c.bottom), t.foreground, m.outline);
        // TRN The tooltip over the overview of the preview timeline: the layer, its height, when it starts and how long it lasts.
        CanvasUi::tooltip_for("##overview_tip", format(_u8L("Layer %1%  Z %2% mm\nStarts at %3%, lasts %4%"), l + 1, layer_z_text(layer_z(l)),
                                                      legend_time(float(m_model.layer_start(l)), translated_legend_units()),
                                                      legend_time(float(m_model.layer_end(l) - m_model.layer_start(l)), translated_legend_units())));
    }
    if (!mouse.held && (m_drag == Drag::Overview || m_drag == Drag::Bracket))
        m_drag = Drag::None;
}

// A track per filament under the curve, filled where its layers print it; on two nozzles, a group per nozzle under its letter.
// Returns the bottom of the last track.
float PreviewTimeline::draw_tracks(const Areas& a)
{
    const CanvasUi::Theme&   t     = theme();
    const CanvasUi::Metrics& m     = metrics();
    const CanvasUi::Painter  paint = CanvasUi::Painter::current();
    const CanvasUi::Rect&    c     = a.curve;
    const double             total = m_model.total_time();
    const auto               x_of  = [&](double time) { return c.left + float(time / total) * c.width(); };
    const float              h     = m.whole_px(CanvasUi::space<4>());
    const float              pitch = m.whole_px(CanvasUi::space<8>());
    const CanvasUi::Font     font  = ui().caption_font();

    std::vector<uint8_t> order = m_model.filaments();
    const auto nozzle_of = [&](uint8_t f) {
        const TimelineFilament* info = filament(f);
        return info != nullptr ? info->nozzle : TimelineFilament::Nozzle::None;
    };
    std::stable_sort(order.begin(), order.end(), [&](uint8_t x, uint8_t y) { return int(nozzle_of(x)) < int(nozzle_of(y)); });
    float y = std::round(a.tracks.top + m.px(CanvasUi::space<4>()));
    std::optional<TimelineFilament::Nozzle> group;
    for (const uint8_t f : order) {
        const TimelineFilament::Nozzle nozzle = nozzle_of(f);
        if (groups_by_nozzle() && group != nozzle) {
            if (group)
                y += m.whole_px(CanvasUi::space<6>());
            group = nozzle;
            if (nozzle != TimelineFilament::Nozzle::None)
                paint.text(font, CanvasUi::Point(a.overview.left, y - m.px(CanvasUi::space<1>())), t.muted_foreground,
                           nozzle == TimelineFilament::Nozzle::Left ?
                               // TRN The left nozzle, by its first letter, beside its filaments on the preview timeline.
                               _u8L_CONTEXT("L", "Nozzle") :
                               // TRN The right nozzle, by its first letter, beside its filaments on the preview timeline.
                               _u8L_CONTEXT("R", "Nozzle"));
        }
        const TimelineFilament* info  = filament(f);
        const CanvasUi::Color   color = info != nullptr ? info->color : t.muted_foreground;
        CanvasUi::Swatch        sample;
        sample.color = color;
        CanvasUi::draw_swatch(paint, CanvasUi::Rect(c.left - m.px(CanvasUi::space<8>()), y, c.left - m.px(CanvasUi::space<8>()) + h, y + h), sample, t.card);
        paint.fill_rect(CanvasUi::Rect(c.left, y, c.right, y + h), t.secondary);
        // A colour as light as the track behind it keeps an outline, as a swatch does.
        const bool outlined = CanvasUi::contrast_ratio(color, t.secondary) < 3.f;
        std::optional<size_t> run;
        for (size_t l = 0; l <= m_model.layers_count(); ++l) {
            const bool prints = l < m_model.layers_count() && m_model.layer_prints_filament(l, f);
            if (prints && !run)
                run = l;
            if (!prints && run) {
                const float          left = std::round(x_of(m_model.layer_start(*run)));
                const CanvasUi::Rect seg(left, y, std::max(left + 1.f, std::round(x_of(m_model.layer_end(l - 1)))), y + h);
                paint.fill_rect(seg, color);
                if (outlined)
                    paint.stroke_rect(seg, t.contrast_outline, m.outline);
                run.reset();
            }
        }
        y += pitch;
    }
    return y - pitch + h;
}

void PreviewTimeline::draw_ribbon(const Areas& a)
{
    const CanvasUi::Theme&   t      = theme();
    const CanvasUi::Metrics& m      = metrics();
    const CanvasUi::Painter  paint  = CanvasUi::Painter::current();
    const CanvasUi::Rect&    r      = a.ribbon;
    const double             offset = ribbon_offset();
    const size_t             in     = m_cursor.in_layer();
    const size_t             layer  = playhead_layer();
    const double             now    = playhead_time();
    const CanvasUi::Font     font   = ui().caption_font();
    const float              radius = m.px(CanvasUi::Radius::sm);
    const float              strip  = m.px(CanvasUi::space<6>());
    const float              tools  = m.px(CanvasUi::space<4>());
    const float              inset  = m.px(CanvasUi::space<2>());
    // Small enough that a clip of the least width holds a number of three digits.
    const float              number = m.px(CanvasUi::space<4>());
    const CanvasUi::Pointer  mouse  = CanvasUi::pointer();
    const auto               units  = translated_legend_units();

    // What stands over the ribbon is drawn after it, out of its clip: the marks of the layers and the start of the range.
    struct Edge
    {
        float                  x;
        std::set<TickCode>::const_iterator mark;
    };
    std::vector<Edge>    marks;
    std::optional<float> range_start;
    {
        const CanvasUi::Painter::Clip clip(paint, r);
        const size_t first = m_model.layer_of(m_scale.move_at_x(offset));
        const size_t last  = m_model.layer_of(m_scale.move_at_x(offset + double(r.width())));
        float        last_label_right = -1e9f;
        for (size_t l = first; l <= last && l < m_model.layers_count(); ++l) {
            const float left  = std::round(r.left + float(m_scale.layer_x(l) - offset));
            const float right = std::round(r.left + float(m_scale.layer_x(l) + m_scale.layer_width(l) - offset));
            const CanvasUi::Rect clip_rect(left + inset, r.top, right - inset, r.bottom);
            const bool before  = l < in;
            const bool after   = l > layer;
            const bool current = l == layer;
            paint.fill_rect(clip_rect, after ? CanvasUi::faded(t.secondary, 0.5f) : t.secondary, radius);
            // The clip under the pointer, as the last frame found it, takes the hover of what is clicked.
            if (m_ribbon_hovered && m_drag == Drag::None && mouse.pos.x >= left && mouse.pos.x < right)
                paint.fill_rect(clip_rect, t.accent, radius);
            if (before)
                paint.hatch(clip_rect, CanvasUi::faded(t.muted_foreground, 0.35f), m.px(CanvasUi::space<6>()), m.outline);
            paint.stroke_rect(clip_rect, current ? t.primary_strong : t.border, m.outline, radius);

            const float  strip_top  = r.bottom - inset - strip - m.px(CanvasUi::space<2>());
            const size_t first_move = m_model.layer_first_move(l);
            const auto   span_rect  = [&](const TimelineSpan& span, float top, float height) {
                const float sl = r.left + float(m_scale.move_x(span.first_move) - offset);
                const float sr = r.left + float(m_scale.move_x(span.end_move - 1) + m_scale.move_width(span.end_move - 1) - offset);
                return CanvasUi::Rect(std::max(sl, clip_rect.left + inset), top, std::min(sr, clip_rect.right - inset), top + height);
            };
            const auto   shade      = [&](CanvasUi::Color color, const TimelineSpan& span) {
                if (before)
                    return CanvasUi::faded(t.muted_foreground, 0.3f);
                return after || m_model.move_start(span.first_move) >= now ? CanvasUi::faded(color, 0.35f) : color;
            };
            for (const TimelineSpan& span : m_model.role_spans(l))
                if (span.value < m_role_colors.size())
                    paint.fill_rect(span_rect(span, strip_top, strip), shade(m_role_colors[span.value], span));
            if (shows_filaments()) {
                const float tools_top = strip_top - inset - tools;
                for (const TimelineSpan& span : m_model.filament_spans(l)) {
                    const TimelineFilament* info = filament(span.value);
                    paint.fill_rect(span_rect(span, tools_top, tools), shade(info != nullptr ? info->color : t.muted_foreground, span));
                }
            }
            if (m_scale.layer_shows_moves(l) && m_scale.move_width(first_move) >= m.px(CanvasUi::space<4>())) {
                const float tick_top = strip_top - m.px(CanvasUi::space<4>()) - (shows_filaments() ? tools + inset : 0.f);
                for (size_t mv = first_move; mv <= m_model.layer_last_move(l); ++mv) {
                    const float x = std::round(r.left + float(m_scale.move_x(mv) - offset));
                    if (x < r.left || x > r.right)
                        continue;
                    paint.line(CanvasUi::Point(x, tick_top), CanvasUi::Point(x, tick_top + m.px(CanvasUi::space<4>())), t.muted_foreground, m.outline);
                }
            }
            // The number of the layer on the left, its time on the right when both fit.
            const std::string label    = std::to_string(l + 1);
            const std::string duration = legend_time(float(m_model.layer_duration(l)), units);
            const float       lw       = font.width(label);
            const float       dw       = font.width(duration);
            const float       text_y   = r.top + inset + m.px(CanvasUi::space<2>());
            if (current || (left + number > last_label_right && lw + 2.f * number < right - left)) {
                paint.text(font, CanvasUi::Point(left + number, text_y), current ? t.primary_strong : t.foreground, label);
                last_label_right = left + number + lw + number;
            }
            if (lw + dw + 3.f * number < right - left)
                paint.text(font, CanvasUi::Point(right - number - dw, text_y), t.inactive_foreground, duration);
            const auto mark = m_marks.at(l);
            if (mark != m_marks.all().end())
                marks.push_back({left + inset, mark});
            if (l == in)
                range_start = left + inset;
        }
    }

    // The playhead, its label over the ribbon so that the numbers of the clips stay readable.
    const float center = std::round(r.left + 0.5f * r.width());
    // TRN The label of the playhead on the preview timeline: its layer and height, as "96 · 19.20".
    const std::string label = format(_u8L("%1% · %2%"), layer + 1, layer_z_text(layer_z(layer)));
    const float       glyph_r = m.px(CanvasUi::space<4>());
    const float       lh      = std::round(font.size() + m.px(CanvasUi::space<4>()));
    const float       above   = m.whole_px(CanvasUi::space<1>());
    const float       text_lw = std::round(font.width(label) + m.px(CanvasUi::space<12>()));
    // A mark whose glyph the label would cover takes a place in the label, before the number.
    const auto        covered = [&](float x, float width) { return std::abs(x - center) < 0.5f * width + glyph_r; };
    std::optional<Edge> inside;
    for (const Edge& edge : marks)
        if (covered(edge.x, text_lw + 2.f * glyph_r + m.px(CanvasUi::space<4>())))
            inside = edge;
    const float glyph_w = inside ? 2.f * glyph_r + m.px(CanvasUi::space<4>()) : 0.f;
    const float lw      = text_lw + glyph_w;
    const CanvasUi::Rect pill(std::round(center - 0.5f * lw), r.top - lh - above, std::round(center - 0.5f * lw) + lw, r.top - above);
    const float       play_w = m.whole_px(CanvasUi::space<2>());
    for (const Edge& edge : marks)
        paint.line(CanvasUi::Point(edge.x, r.top - m.px(CanvasUi::space<4>())), CanvasUi::Point(edge.x, r.bottom), m_marks.color(edge.mark),
                   m.px(CanvasUi::Stroke::md));
    paint.fill_rect(CanvasUi::Rect(center - std::round(0.5f * play_w), pill.bottom, center - std::round(0.5f * play_w) + play_w, r.bottom), t.primary_strong);
    paint.fill_rect(pill, t.tooltip, radius);
    const float text_left = pill.left + m.px(CanvasUi::space<6>()) + glyph_w;
    if (inside)
        draw_mark_glyph(CanvasUi::Point(pill.left + m.px(CanvasUi::space<6>()) + glyph_r, pill.top + 0.5f * lh), inside->mark->type,
                        m_marks.color(inside->mark), glyph_r, t.tooltip);
    paint.text(font, CanvasUi::Point(text_left, std::round(pill.top + 0.5f * (lh - font.size()))), t.tooltip_foreground, label);
    for (const Edge& edge : marks)
        if (!inside || edge.mark != inside->mark)
            draw_mark_glyph(CanvasUi::Point(edge.x, r.top - m.px(CanvasUi::space<8>())), edge.mark->type, m_marks.color(edge.mark), glyph_r);
    if (range_start && in > 0) {
        const float x   = std::round(*range_start);
        const float arm = m.px(CanvasUi::space<4>());
        const float w   = m.px(CanvasUi::Stroke::md);
        paint.line(CanvasUi::Point(x, r.top), CanvasUi::Point(x, r.bottom), t.primary_strong, w);
        paint.line(CanvasUi::Point(x, r.top), CanvasUi::Point(x + arm, r.top), t.primary_strong, w);
        paint.line(CanvasUi::Point(x, r.bottom), CanvasUi::Point(x + arm, r.bottom), t.primary_strong, w);
    }


    const CanvasUi::ZoneState z = CanvasUi::zone("##ribbon", r, CanvasUi::Cursor::ResizeHorizontal);
    m_ribbon_hovered            = z.hovered;
    const size_t under = m_model.layer_of(m_scale.move_at_x(offset + double(mouse.pos.x - r.left)));
    if (z.double_clicked) {
        jump_to_layer(under);
        if (!single_layer())
            toggle_single_layer();
        m_drag = Drag::None;
        return;
    }
    if (z.pressed && m_drag == Drag::None) {
        m_drag              = Drag::Ribbon;
        m_drag_start_x      = mouse.pos.x;
        m_drag_start_offset = offset;
        m_drag_moved        = false;
        m_playback.stop();
    }
    if (m_drag == Drag::Ribbon && mouse.held) {
        const float dx = mouse.pos.x - m_drag_start_x;
        if (std::abs(dx) >= m.px(CanvasUi::space<4>()))
            m_drag_moved = true;
        if (m_drag_moved) {
            const double center_x = m_drag_start_offset + 0.5 * double(r.width()) - double(dx);
            const size_t move     = m_scale.move_at_x(center_x);
            set_playhead(m_snap ? m_model.layer_last_move(m_model.layer_of(move)) : move);
        }
    }
    if (m_drag == Drag::Ribbon && !mouse.held) {
        if (!m_drag_moved) {
            const size_t move = m_scale.move_at_x(offset + double(mouse.pos.x - r.left));
            set_playhead(m_snap ? m_model.layer_last_move(m_model.layer_of(move)) : move);
        }
        m_drag = Drag::None;
    }
    if (z.hovered && m_drag == Drag::None) {
        // The line types that take the most of the layer's time.
        std::string shares;
        const double duration = m_model.layer_duration(under);
        const auto   times    = m_model.role_times(under);
        for (size_t i = 0, shown = 0; i < times.size() && shown < 3; ++i) {
            if (times[i].first >= m_role_names.size() || duration <= 0.0)
                continue;
            if (!shares.empty())
                shares += "\n";
            // TRN The share of a line type in the time of a layer, in the tooltip of the preview timeline: "Outer wall 30%".
            // xgettext:no-c-format, no-boost-format
            shares += format(_u8L("%1% %2%%%"), m_role_names[times[i].first], std::lround(100.0 * times[i].second / duration));
            ++shown;
        }
        // TRN The tooltip of a layer on the ribbon of the preview timeline: its number, height and time, then what it prints.
        std::string tip = format(_u8L("Layer %1% · Z %2% · %3%"), under + 1, layer_z_text(layer_z(under)), legend_time(float(duration), units));
        if (!shares.empty())
            tip += "\n" + shares;
        // TRN The last line of the tooltip of a layer on the ribbon of the preview timeline.
        tip += "\n" + _u8L("Double-click: this layer only");
        CanvasUi::tooltip_for("##ribbon_tip", tip);
    }
    if (mouse.context_pressed && r.contains(mouse.pos) && m_marks.editable()) {
        m_menu_layer     = under;
        m_menu_anchor    = mouse.pos;
        m_menu_requested = true;
    }
}

void PreviewTimeline::draw_mark_glyph(const CanvasUi::Point& c, Type type, const CanvasUi::Color& color, float radius,
                                      const std::optional<CanvasUi::Color>& background) const
{
    const CanvasUi::Painter paint = CanvasUi::Painter::current();
    switch (type) {
    case PausePrint: {
        const float bar  = std::max(1.f, std::round(0.72f * radius));
        const float gap  = std::max(1.f, std::round(0.48f * radius));
        const float top  = std::round(c.y - radius);
        const float left = std::round(c.x - 0.5f * gap) - bar;
        paint.fill_rect(CanvasUi::Rect(left, top, left + bar, top + 2.f * std::round(radius)), color);
        paint.fill_rect(CanvasUi::Rect(left + bar + gap, top, left + 2.f * bar + gap, top + 2.f * std::round(radius)), color);
        break;
    }
    case Custom:
    case Template:
        paint.fill_convex({CanvasUi::Point(c.x, c.y - radius), CanvasUi::Point(c.x + radius, c.y), CanvasUi::Point(c.x, c.y + radius),
                           CanvasUi::Point(c.x - radius, c.y)},
                          color);
        break;
    default: paint.fill_circle(c, radius, color); break;
    }
    if (CanvasUi::contrast_ratio(color, background.value_or(theme().card)) < 3.f)
        paint.stroke_circle(c, radius + 1.f, theme().contrast_outline);
}

void PreviewTimeline::open_mark(size_t layer, const CanvasUi::Point& at)
{
    const auto mark = m_marks.at(layer);
    m_mark_layer    = layer;
    m_mark_anchor   = at;
    m_mark_draft    = m_marks.has(mark) && mark->type == Custom ? mark->extra : std::string();
    m_mark_requested     = true;
}

void PreviewTimeline::draw_marks_list()
{
    if (m_list_requested) {
        CanvasUi::open_popup("##timeline_marks");
        m_list_requested = false;
    }
    m_list_open = CanvasUi::popup_open("##timeline_marks");
    if (!m_list_open)
        return;
    const std::vector<size_t> layers = m_list_layers;
    const std::optional<int>  picked = CanvasUi::show_menu_popup("##timeline_marks", CanvasUi::Positioner::below(m_list_anchor, metrics().popup_side_offset), [&]() {
        std::vector<CanvasUi::MenuItem> items;
        for (const size_t l : layers) {
            const auto it = m_marks.at(l);
            if (it == m_marks.all().end())
                continue;
            CanvasUi::MenuItem item = CanvasUi::MenuItem::item(int(l), mark_type_name(it->type));
            // TRN A row of the list of marks on the preview timeline: the layer and height of the mark.
            item.value = format(_u8L("Layer %1% · %2% mm · %3%"), l + 1, layer_z_text(layer_z(l)),
                                legend_time(float(m_model.layer_start(l)), translated_legend_units()));
            items.push_back(std::move(item));
        }
        return items;
    }());
    if (picked) {
        const size_t l = size_t(*picked);
        jump_to_layer(l);
        open_mark(l, CanvasUi::Point(m_list_anchor.left, m_areas.bar.top));
    }
}

void PreviewTimeline::draw_mark_popover()
{
    const CanvasUi::Metrics& m = metrics();
    const CanvasUi::Theme&   t = theme();
    if (m_mark_requested) {
        CanvasUi::open_popup("##timeline_mark");
        m_mark_requested = false;
    }
    if (!CanvasUi::popup_open("##timeline_mark"))
        return;
    const auto  it      = m_marks.at(m_mark_layer);
    const bool  creating = it == m_marks.all().end();
    const Type  type    = creating ? Custom : it->type;
    const bool  code    = type == Custom;
    const float width   = m.px(CanvasUi::space<320>());
    const float line    = ui().regular_font().size() + m.item_gap;
    const float area_h  = m.px(CanvasUi::space<96>());
    const float buttons = CanvasUi::button_height(m);
    float       height  = 2.f * line + m.item_gap + buttons;
    if (code)
        height += area_h + m.item_gap;
    if (type == ToolChange && m_marks.extruder_colors().size() > 1)
        height += m.control_height + m.item_gap;

    CanvasUi::PopoverOptions options;
    options.title   = mark_type_name(type);
    options.content = CanvasUi::Size(width, height);
    CanvasUi::Positioner anchor = CanvasUi::Positioner::point(m_mark_anchor.x, m_mark_anchor.y);
    anchor.y.forward = false;
    anchor.y.backward_from = m_mark_anchor.y - m.popup_side_offset;
    CanvasUi::Popover popover("##timeline_mark", anchor, options);
    if (!popover.open())
        return;
    const CanvasUi::Rect    c     = popover.content();
    const CanvasUi::Painter paint = CanvasUi::Painter::current();
    float                   y     = c.top;
    // TRN Where a mark of the preview timeline stands: its layer and its height.
    paint.text(ui().regular_font(), CanvasUi::Point(c.left, y), t.muted_foreground,
               format(_u8L("Layer %1% · Z %2%"), m_mark_layer + 1, layer_z_text(layer_z(m_mark_layer))));
    y += line;
    // TRN When a mark of the preview timeline runs: before its layer is printed.
    paint.text(ui().regular_font(), CanvasUi::Point(c.left, y), t.foreground, format(_u8L("Runs before layer %1% starts"), m_mark_layer + 1));
    y += line + m.item_gap;

    const bool editable = m_marks.editable();
    if (code) {
        CanvasUi::place(CanvasUi::Point(c.left, y));
        CanvasUi::TextAreaOptions area;
        area.size         = CanvasUi::Size(width, area_h);
        area.code         = true;
        area.focus        = true;
        area.availability = editable ? CanvasUi::Availability{} : CanvasUi::Availability{false, {}};
        CanvasUi::text_area("##mark_code", m_mark_draft, area);
        y += area_h + m.item_gap;
    }
    if (type == ToolChange && m_marks.extruder_colors().size() > 1 && !creating) {
        std::vector<CanvasUi::MenuItem> items;
        for (size_t i = 0; i < m_marks.extruder_colors().size(); ++i)
            items.push_back(CanvasUi::MenuItem::radio_item(int(i + 1), format(_u8L("Filament %1%"), i + 1), it->extruder == int(i + 1)));
        CanvasUi::place(CanvasUi::Point(c.left, y));
        CanvasUi::SelectOptions select;
        select.width        = width;
        select.availability = editable && m_marks.can_change_color() ? CanvasUi::Availability{} : CanvasUi::Availability{false, {}};
        if (const std::optional<int> picked = CanvasUi::select("##mark_filament", format(_u8L("Filament %1%"), it->extruder), items, select))
            m_marks.add(m_mark_layer, ToolChange, *picked);
        y += m.control_height + m.item_gap;
    }

    const CanvasUi::FontMeasure measure;
    const float done_w   = CanvasUi::button_width(m, measure, _u8L("Done"));
    const float delete_w = CanvasUi::button_width(m, measure, _u8L("Delete"));
    if (editable && !creating) {
        CanvasUi::place(CanvasUi::Point(c.right - done_w - m.inline_gap - delete_w, y));
        CanvasUi::ButtonOptions remove;
        remove.variant = CanvasUi::ButtonVariant::Ghost;
        if (CanvasUi::button("##mark_delete", _u8L("Delete"), remove)) {
            m_marks.erase(m_mark_layer);
            popover.close();
        }
    }
    CanvasUi::place(CanvasUi::Point(c.right - done_w, y));
    CanvasUi::ButtonOptions done;
    done.variant = CanvasUi::ButtonVariant::Default;
    if (CanvasUi::button("##mark_done", _u8L("Done"), done)) {
        if (code && editable) {
            const std::string text = trimmed(m_mark_draft);
            if (text.empty()) {
                if (!creating)
                    m_marks.erase(m_mark_layer);
            } else if (creating || it->extra != m_mark_draft)
                m_marks.set_custom(m_mark_layer, m_mark_draft);
        }
        popover.close();
    }
}

std::vector<CanvasUi::MenuItem> PreviewTimeline::layer_menu_items(size_t layer, bool additions_only) const
{
    std::vector<CanvasUi::MenuItem> items;
    const auto it = m_marks.at(layer);
    if (it == m_marks.all().end()) {
        items.push_back(CanvasUi::MenuItem::item(AddPause, _u8L("Add Pause")));
        items.push_back(CanvasUi::MenuItem::item(AddCustom, _u8L("Add Custom G-code")));
        if (m_marks.template_available())
            items.push_back(CanvasUi::MenuItem::item(AddTemplate, _u8L("Add Custom Template")));
        if (!additions_only)
            items.push_back(CanvasUi::MenuItem::item(JumpTo, _u8L("Jump to layer")));
    } else if (additions_only)
        return items;
    else if (it->type == PausePrint)
        items.push_back(CanvasUi::MenuItem::item(DeleteMark, _u8L("Delete Pause")));
    else if (it->type == Template)
        items.push_back(CanvasUi::MenuItem::item(DeleteMark, _u8L("Delete Custom Template")));
    else if (it->type == Custom) {
        items.push_back(CanvasUi::MenuItem::item(EditCustom, _u8L("Edit Custom G-code")));
        items.push_back(CanvasUi::MenuItem::item(DeleteMark, _u8L("Delete Custom G-code")));
    }
    if (m_marks.extruder_colors().size() > 1 && (it == m_marks.all().end() || it->type == ToolChange)) {
        items.push_back(CanvasUi::MenuItem::group_label(_u8L("Change Filament")));
        for (size_t i = 0; i < m_marks.extruder_colors().size(); ++i) {
            CanvasUi::MenuItem item = CanvasUi::MenuItem::item(FilamentBase + int(i + 1), format(_u8L("Filament %1%"), i + 1));
            if (!m_marks.can_change_color())
                item.availability = CanvasUi::Availability{false, _u8L("The filament cannot be changed in this print.")};
            items.push_back(std::move(item));
        }
        if (it != m_marks.all().end())
            items.push_back(CanvasUi::MenuItem::item(DeleteMark, _u8L("Delete Filament Change")));
    }
    return items;
}

void PreviewTimeline::apply_layer_menu(int picked, size_t layer, const CanvasUi::Point& anchor)
{
    switch (picked) {
    case AddPause: m_marks.add(layer, PausePrint); break;
    case AddTemplate: m_marks.add(layer, Template); break;
    case AddCustom:
    case EditCustom:
        jump_to_layer(layer);
        open_mark(layer, anchor);
        break;
    case JumpTo: open_go_to_layer(); break;
    case DeleteMark: m_marks.erase(layer); break;
    default:
        if (picked > FilamentBase)
            m_marks.add(layer, ToolChange, picked - FilamentBase);
        break;
    }
}

void PreviewTimeline::draw_layer_menu()
{
    if (m_menu_requested) {
        CanvasUi::open_popup("##timeline_layer_menu");
        m_menu_requested = false;
    }
    const size_t             layer  = m_menu_layer;
    const std::optional<int> picked = CanvasUi::menu_popup("##timeline_layer_menu", CanvasUi::Positioner::point(m_menu_anchor.x, m_menu_anchor.y),
                                                           [&]() { return layer_menu_items(layer, false); });
    if (picked)
        apply_layer_menu(*picked, layer, m_menu_anchor);
}

void PreviewTimeline::draw_filament_menu()
{
    if (m_filaments_requested) {
        CanvasUi::open_popup("##timeline_filaments");
        m_filaments_requested = false;
    }
    const std::optional<int> picked =
        CanvasUi::menu_popup("##timeline_filaments", CanvasUi::Positioner::below(m_filament_anchor, metrics().popup_side_offset), [this]() {
            std::vector<CanvasUi::MenuItem> items;
            for (size_t i = 0; i < m_marks.extruder_colors().size(); ++i)
                // TRN An item of the menu of filaments the filament changes to on the preview timeline.
                items.push_back(CanvasUi::MenuItem::item(int(i + 1), format(_u8L("Filament %1%"), i + 1)));
            return items;
        });
    if (picked)
        m_marks.add(m_filament_layer, ToolChange, *picked);
}

void PreviewTimeline::draw_overflow_menu()
{
    if (m_overflow_requested) {
        CanvasUi::open_popup("##timeline_overflow");
        m_overflow_requested = false;
    }
    m_overflow_open = CanvasUi::popup_open("##timeline_overflow");
    enum : int { MovesBack, MovesForward, Snap, ZoomIn, ZoomOut, FitLayer, SpeedBase = 100 };
    const std::optional<int> picked =
        CanvasUi::menu_popup("##timeline_overflow", CanvasUi::Positioner::point(m_overflow_anchor.x, m_overflow_anchor.y), [this]() {
            std::vector<CanvasUi::MenuItem> items;
            const auto separate = [&items]() {
                if (!items.empty())
                    items.push_back(CanvasUi::MenuItem::separator());
            };
            if (m_overflowed.steps) {
                items.push_back(CanvasUi::MenuItem::item(MovesBack, _u8L("Previous move"), key(Shortcut::MovesSliderLeft)));
                items.push_back(CanvasUi::MenuItem::item(MovesForward, _u8L("Next move"), key(Shortcut::MovesSliderRight)));
            }
            if (m_overflowed.snap)
                separate();
            if (m_overflowed.snap)
                items.push_back(CanvasUi::MenuItem::checkbox_item(Snap, _u8L("Snap to layers"), m_snap));
            if (m_overflowed.zoom) {
                separate();
                items.push_back(CanvasUi::MenuItem::item(ZoomIn, _u8L("Zoom in")));
                items.push_back(CanvasUi::MenuItem::item(ZoomOut, _u8L("Zoom out")));
                items.push_back(CanvasUi::MenuItem::item(FitLayer, _u8L("Fit the layer")));
            }
            if (m_overflowed.speed) {
                items.push_back(CanvasUi::MenuItem::group_label(_u8L("Playback speed")));
                for (size_t i = 0; i < std::size(SPEEDS); ++i)
                    items.push_back(CanvasUi::MenuItem::radio_item(SpeedBase + int(i), speed_label(SPEEDS[i]), m_playback.speed() == SPEEDS[i]));
            }
            return items;
        });
    if (!picked)
        return;
    switch (*picked) {
    case MovesBack: step_moves(-1); break;
    case MovesForward: step_moves(1); break;
    case Snap: toggle_snap(); break;
    case ZoomIn: zoom_by(ZOOM_STEP); break;
    case ZoomOut: zoom_by(1.0 / ZOOM_STEP); break;
    case FitLayer: fit_layer(); break;
    default:
        if (*picked >= SpeedBase)
            m_playback.set_speed(SPEEDS[size_t(*picked - SpeedBase)]);
        break;
    }
}

} // namespace GUI
} // namespace Slic3r
