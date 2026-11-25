#include "PreviewTimeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "libslic3r/CustomGCode.hpp"

#include "CanvasUi/Context.hpp"
#include "CanvasUi/Font.hpp"
#include "CanvasUi/Input.hpp"
#include "CanvasUi/Layout.hpp"
#include "CanvasUi/Metrics.hpp"
#include "CanvasUi/Paint.hpp"
#include "CanvasUi/Swatch.hpp"
#include "CanvasUi/Theme.hpp"
#include "CanvasUi/Tokens.hpp"
#include "CanvasUi/Tooltip.hpp"
#include "CanvasUi/Types.hpp"
#include "CanvasUi/Zone.hpp"
#include "I18N.hpp"
#include "LegendText.hpp"
#include "PreviewMarks.hpp"
#include "PreviewPanelParts.hpp"
#include "PreviewTimelineParts.hpp"
#include "Shortcuts.hpp"
#include "TimelineMarks.hpp"
#include "TimelineModel.hpp"
#include "format.hpp"

namespace Slic3r {
namespace GUI {

using namespace timeline_parts;

void PreviewTimeline::draw_overview(const Areas& a)
{
    const CanvasUi::Theme&  t     = theme();
    const TimelineSizes&    z     = m_sizes;
    const CanvasUi::Painter paint = CanvasUi::Painter::current();
    const CanvasUi::Rect&   c     = a.bars;
    const double            total = m_model.total_time();
    if (total <= 0.0 || c.width() <= 0.f)
        return;
    const auto   x_of  = [&](double time) { return c.left + float(time / total) * c.width(); };
    const size_t in    = m_position.in_layer();
    const size_t layer = playhead_layer();
    // A range swept over the overview shows where it will be, the bracket and the playhead at its ends, until the button goes up.
    const bool sweeping  = m_drag == Drag::Range && m_drag_moved;
    size_t     band_from = in, band_to = layer;
    if (sweeping) {
        const size_t here = m_model.layer_at_time(std::clamp(double(CanvasUi::pointer().pos.x - c.left) / double(c.width()) * total, 0.0, total));
        band_from         = std::min(m_range_drag_start, here);
        band_to           = std::max(m_range_drag_start, here);
    }
    const float band_left  = std::round(x_of(m_model.layer_start(band_from)));
    const float band_right = std::round(x_of(sweeping ? m_model.layer_end(band_to) : playhead_time()));
    paint.fill_rect(CanvasUi::Rect(band_left, c.top, std::max(band_left + 1.f, band_right), c.bottom), CanvasUi::faded(t.primary, TimelineSizes::BAND_ALPHA));

    refresh_columns(c);
    draw_bars(c, band_from, band_to, band_right);
    const OverviewHandles handles = overview_handles(a, band_left, band_right);
    draw_overview_marks(a, band_right);
    draw_ruler(c);

    draw_bracket(paint, t.primary_strong, band_left, c.top, c.bottom, z.arm, z.stroke);
    // The tracks first, so that the playhead runs over them down to the last one.
    const float play_end = shows_filaments() ? draw_tracks(a) : c.bottom;
    draw_playhead_line(paint, t.primary_strong, band_right, c.top, play_end, z.playhead);
    paint.fill_rect(CanvasUi::Rect(band_right - z.arm, c.top - z.arm, band_right + z.arm, c.top + z.playhead), t.primary_strong,
                    metrics().px(CanvasUi::Radius::sm));
    draw_overview_input(a, handles);
}

void PreviewTimeline::refresh_columns(const CanvasUi::Rect& bars)
{
    if (m_columns_size.width == bars.width() && m_columns_size.height == bars.height())
        return;
    m_columns_size    = CanvasUi::Size(bars.width(), bars.height());
    m_columns         = m_model.overview_columns(size_t(std::max(0.f, std::ceil(bars.width()))));
    m_columns_longest = 0.0;
    for (const TimelineOverviewColumn& column : m_columns)
        m_columns_longest = std::max(m_columns_longest, column.longest);
}

// A bar per column, as high as the longest layer under it, at 3:1 to what is behind it; in the range shown, up to the playhead,
// the bars take the primary colour, which is why the band is fainter than the selection. Columns of one height and one state
// are drawn as one rectangle. The height of the layers runs over them as a line in the foreground, at 3:1 to the bars.
void PreviewTimeline::draw_bars(const CanvasUi::Rect& c, size_t band_from, size_t band_to, float band_right)
{
    const CanvasUi::Theme&  t     = theme();
    const CanvasUi::Painter paint = CanvasUi::Painter::current();
    const float             room  = c.height() - m_sizes.bars_room_top;
    const auto bar_h   = [&](const TimelineOverviewColumn& column) {
        return m_columns_longest > 0.0 ? std::max(1.f, std::round(float(column.longest / m_columns_longest) * room)) : 1.f;
    };
    const auto in_band = [&](size_t i) {
        return m_columns[i].layer >= band_from && m_columns[i].layer <= band_to && c.left + float(i) < band_right;
    };
    {
        const CanvasUi::Painter::SharpFills sharp(paint);
        size_t start = 0;
        for (size_t i = 1; i <= m_columns.size(); ++i) {
            const TimelineOverviewColumn& first = m_columns[start];
            if (i < m_columns.size() && bar_h(m_columns[i]) == bar_h(first) && in_band(i) == in_band(start))
                continue;
            paint.fill_rect(CanvasUi::Rect(c.left + float(start), c.bottom - bar_h(first), std::min(c.right, c.left + float(i)), c.bottom),
                            in_band(start) ? t.primary : CanvasUi::faded(t.muted_foreground, TimelineSizes::BAR_ALPHA));
            start = i;
        }
    }
    if (m_z_max > 0.f && !m_columns.empty()) {
        std::vector<CanvasUi::Point> line;
        line.reserve(m_columns.size());
        for (size_t i = 0; i < m_columns.size(); ++i)
            line.emplace_back(c.left + float(i) + 0.5f, c.bottom - m_model.layer_z(m_columns[i].layer) / m_z_max * room);
        paint.polyline(line, t.foreground, m_sizes.stroke, false);
    }
    paint.line(CanvasUi::Point(c.left, c.bottom), CanvasUi::Point(c.right, c.bottom), t.border, metrics().outline);
}

// The ruler stands inside the bars, its labels on a patch of the card so that they read over them.
void PreviewTimeline::draw_ruler(const CanvasUi::Rect& c)
{
    const CanvasUi::Theme&  t     = theme();
    const TimelineSizes&    z     = m_sizes;
    const CanvasUi::Painter paint = CanvasUi::Painter::current();
    const CanvasUi::Font    font  = ui().caption_font();
    const double            total = m_model.total_time();
    for (const double tick : time_ruler_divisions(total, c.width(), z.ruler_spacing)) {
        if (tick <= 0.0)
            continue;
        const float x     = std::round(c.left + float(tick / total) * c.width());
        const auto  label = ruler_label(tick);
        const float lx    = x + z.ruler_label_gap;
        const float ly    = std::round(c.bottom - font.size() - z.ruler_label_gap);
        if (lx + font.width(label) + z.ruler_patch > c.right)
            continue;
        paint.line(CanvasUi::Point(x, c.bottom - z.ruler_tick), CanvasUi::Point(x, c.bottom), t.muted_foreground, metrics().outline);
        paint.fill_rect(CanvasUi::Rect(lx - z.ruler_patch, ly, lx + font.width(label) + z.ruler_patch, ly + font.size()), t.card,
                        metrics().px(CanvasUi::Radius::sm));
        paint.text(font, CanvasUi::Point(lx, ly), t.muted_foreground, label);
    }
}

// The marks over the bars, each with a line down to the axis; those too close together share a badge with their count.
void PreviewTimeline::draw_overview_marks(const Areas& a, float play_x)
{
    const CanvasUi::Theme&  t     = theme();
    const TimelineSizes&    z     = m_sizes;
    const CanvasUi::Painter paint = CanvasUi::Painter::current();
    const CanvasUi::Rect&   c     = a.bars;
    const CanvasUi::Font    font  = ui().caption_font();
    const double            total = m_model.total_time();
    std::vector<TimelineMarks::Iterator> marks;
    std::vector<float>                   positions;
    for (auto it = m_marks.all().begin(); it != m_marks.all().end(); ++it) {
        if (size_t(it->tick) >= m_model.layers_count())
            break;
        marks.push_back(it);
        positions.push_back(c.left + float(m_model.layer_start(size_t(it->tick)) / total) * c.width());
    }
    const float marks_y = std::round(0.5f * (a.overview.top + c.top));
    const float box     = z.overview_glyph_box;
    for (const MarkGroup& group : group_marks_by_position(positions, box + z.group_gap)) {
        // A mark on the playhead's line stands beside it.
        float x = std::round(group.pos);
        if (std::abs(x - play_x) < 0.5f * box + z.playhead)
            x = std::round(x <= play_x ? play_x - 0.5f * box - z.playhead : play_x + 0.5f * box + z.playhead);
        // As tall as it is wide: the band of the marks, and the top of the bars under it.
        const CanvasUi::Rect area(x - 0.5f * z.target, a.overview.top, x + 0.5f * z.target, a.overview.top + z.target);
        CanvasUi::ScopedId   scope(int(group.first));
        const CanvasUi::ZoneState zone = CanvasUi::zone("##mark", area, group.count == 1 ? CanvasUi::Cursor::Pointer : CanvasUi::Cursor::Default);
        // The line of a mark, as on the ribbon; one too faint on the card takes the ring's colour.
        const CanvasUi::Color own        = group.count == 1 ? m_marks.color(marks[group.first]) : t.muted_foreground;
        const CanvasUi::Color line_color = CanvasUi::contrast_ratio(own, t.card) >= 3.f ? own : CanvasUi::outline_on(t, t.card);
        paint.line(CanvasUi::Point(x, marks_y + 0.5f * box), CanvasUi::Point(x, c.bottom), line_color, z.stroke);
        if (group.count == 1) {
            const auto it = marks[group.first];
            paint.surface(CanvasUi::Rect(x - 0.5f * box, marks_y - 0.5f * box, x + 0.5f * box, marks_y + 0.5f * box), metrics().px(CanvasUi::Radius::sm),
                          zone.hovered, zone.held);
            draw_mark(CanvasUi::Point(x, marks_y), it->type, m_marks.color(it), z.glyph_radius);
        } else {
            const std::string count = std::to_string(group.count);
            const float       w     = std::max(box, 2.f * std::round(0.5f * (font.width(count) + z.count_pad)));
            const CanvasUi::Rect pill(x - 0.5f * w, marks_y - 0.5f * box, x + 0.5f * w, marks_y + 0.5f * box);
            paint.fill_rect(pill, t.tooltip, metrics().px(CanvasUi::Radius::sm));
            paint.text(font, CanvasUi::Point(std::round(x - 0.5f * font.width(count)), std::round(marks_y - 0.5f * font.size())), t.tooltip_foreground, count);
        }
        if (zone.hovered && !zone.held && !m_list_open) {
            m_list_layers.clear();
            for (size_t i = group.first; i < group.first + group.count; ++i)
                m_list_layers.push_back(size_t(marks[i]->tick));
            m_list_anchor = area;
            if (group.count > 1)
                m_requested.marks_list = true;
            else {
                const auto        it  = marks[group.first];
                const std::string tip = mark_type_name(it->type) + " · " + layer_text(size_t(it->tick), layer_z(size_t(it->tick))) + " · " +
                                        legend_time(float(m_model.layer_start(size_t(it->tick))), translated_legend_units());
                const std::string code = trimmed(it->type == CustomGCode::Custom ? it->extra : m_marks.gcode(it->type));
                CanvasUi::tooltip_for("##mark_tip", code.empty() ? tip : tip + "\n" + code);
            }
        }
        if (zone.released && group.count == 1) {
            const size_t mark = size_t(marks[group.first]->tick);
            jump_to_layer(mark);
            open_mark(mark, CanvasUi::Point(x, a.bar.top));
        }
    }
}

PreviewTimeline::OverviewHandles PreviewTimeline::overview_handles(const Areas& a, float bracket_x, float play_x)
{
    const TimelineSizes&  z = m_sizes;
    const CanvasUi::Rect& c = a.bars;
    OverviewHandles       h;
    h.playhead = CanvasUi::zone("##overview_playhead", CanvasUi::Rect(play_x - 0.5f * z.target, c.top - z.arm, play_x + 0.5f * z.target, a.overview.bottom),
                                CanvasUi::Cursor::ResizeHorizontal);
    if (h.playhead.pressed && m_drag == Drag::None) {
        m_drag = Drag::OverviewPlayhead;
        m_playback.stop();
    }
    const float reach = play_x > bracket_x ? std::min(0.5f * z.target, std::max(1.f, 0.5f * (play_x - bracket_x))) : 0.5f * z.target;
    h.bracket = CanvasUi::zone("##bracket", CanvasUi::Rect(bracket_x - 0.5f * z.target, c.top, bracket_x + reach, c.bottom),
                               CanvasUi::Cursor::ResizeHorizontal);
    if (h.bracket.hovered && m_drag == Drag::None)
        CanvasUi::tooltip_for("##bracket_tip", _u8L("Start of the shown layers"), key(Shortcut::TimelineSetIn));
    if (h.bracket.pressed && m_drag == Drag::None)
        m_drag = Drag::Bracket;
    return h;
}

// A click away from the bracket and the playhead jumps, a sweep picks the range of layers it covers.
void PreviewTimeline::draw_overview_input(const Areas& a, const OverviewHandles& handles)
{
    const CanvasUi::Theme&  t      = theme();
    const TimelineSizes&    z      = m_sizes;
    const CanvasUi::Painter paint  = CanvasUi::Painter::current();
    const CanvasUi::Rect&   c      = a.bars;
    const double            total  = m_model.total_time();
    const auto              t_of   = [&](float x) { return std::clamp(double(x - c.left) / double(c.width()) * total, 0.0, total); };
    const CanvasUi::Pointer mouse  = CanvasUi::pointer();

    const CanvasUi::ZoneState zone = CanvasUi::zone("##overview", CanvasUi::Rect(c.left, c.top, c.right, a.overview.bottom), CanvasUi::Cursor::ResizeHorizontal);
    if (zone.pressed && m_drag == Drag::None) {
        m_drag             = Drag::Range;
        m_drag_start_x     = mouse.pos.x;
        m_drag_moved       = false;
        m_range_drag_start = m_model.layer_at_time(t_of(mouse.pos.x));
    }
    if (m_drag == Drag::Range && mouse.held) {
        if (std::abs(mouse.pos.x - m_drag_start_x) >= z.drag_threshold)
            m_drag_moved = true;
        if (m_drag_moved) {
            const size_t here = m_model.layer_at_time(t_of(mouse.pos.x));
            const size_t lo = std::min(m_range_drag_start, here), hi = std::max(m_range_drag_start, here);
            const auto   units = translated_legend_units();
            // TRN While a range is swept over the overview of the preview timeline: the layers it covers and when they print.
            CanvasUi::tooltip_for("##range_sweep_tip", format(_u8L("Layers %1%–%2% · %3% → %4%"), lo + 1, hi + 1,
                                                              legend_time(float(m_model.layer_start(lo)), units),
                                                              legend_time(float(m_model.layer_end(hi)), units)));
        }
    }
    if (m_drag == Drag::Range && !mouse.held) {
        if (m_drag_moved) {
            apply_range(m_range_drag_start, m_model.layer_at_time(t_of(mouse.pos.x)), false);
        } else
            jump(snapped(m_model.move_at_time(t_of(mouse.pos.x))));
        m_drag = Drag::None;
    }
    if (m_drag == Drag::OverviewPlayhead && mouse.held) {
        jump(snapped(m_model.move_at_time(t_of(mouse.pos.x))));
    }
    if (m_drag == Drag::Bracket && mouse.held) {
        const size_t move         = m_model.move_at_time(t_of(mouse.pos.x));
        size_t       target_layer = m_model.layer_of(move);
        if (!m_snap && target_layer + 1 < m_model.layers_count() &&
            t_of(mouse.pos.x) > 0.5 * (m_model.layer_start(target_layer) + m_model.layer_end(target_layer)))
            ++target_layer;
        change_position([&] { m_position.set_in_layer(m_model, target_layer); });
    }
    if (zone.hovered && m_drag == Drag::None && !handles.bracket.hovered && !handles.playhead.hovered) {
        const double time = t_of(mouse.pos.x);
        const size_t l    = m_model.layer_at_time(time);
        paint.line(CanvasUi::Point(mouse.pos.x, c.top), CanvasUi::Point(mouse.pos.x, c.bottom), t.foreground, metrics().outline);
        // TRN The tooltip over the overview of the preview timeline: the layer, its height, when it starts and how long it lasts.
        CanvasUi::tooltip_for("##overview_tip", layer_text(l, layer_z(l)) + "\n" +
                                                    // TRN In the tooltip over the overview of the preview timeline: when the layer starts and how long it lasts.
                                                    format(_u8L("Starts at %1%, lasts %2%"), legend_time(float(m_model.layer_start(l)), translated_legend_units()),
                                                           legend_time(float(m_model.layer_end(l) - m_model.layer_start(l)), translated_legend_units())));
    }
    if (!mouse.held && (m_drag == Drag::OverviewPlayhead || m_drag == Drag::Bracket))
        m_drag = Drag::None;
}

// A track per filament under the bars, filled where its layers print it; on two nozzles, a group per nozzle under its letter.
// Returns the bottom of the last track.
float PreviewTimeline::draw_tracks(const Areas& a)
{
    const CanvasUi::Theme&  t     = theme();
    const TimelineSizes&    z     = m_sizes;
    const CanvasUi::Painter paint = CanvasUi::Painter::current();
    const CanvasUi::Rect&   c     = a.bars;
    const double            total = m_model.total_time();
    const auto              x_of  = [&](double time) { return c.left + float(time / total) * c.width(); };
    const CanvasUi::Font    font  = ui().caption_font();

    std::vector<uint8_t> order = m_model.filaments();
    const auto nozzle_of = [&](uint8_t f) {
        const TimelineFilament* info = filament(f);
        return info != nullptr ? info->nozzle : TimelineFilament::Nozzle::None;
    };
    std::stable_sort(order.begin(), order.end(), [&](uint8_t x, uint8_t y) { return int(nozzle_of(x)) < int(nozzle_of(y)); });
    float y = std::round(a.tracks.top + z.tracks_top);
    std::optional<TimelineFilament::Nozzle> group;
    for (const uint8_t f : order) {
        const TimelineFilament::Nozzle nozzle = nozzle_of(f);
        if (groups_by_nozzle() && group != nozzle) {
            if (group)
                y += z.nozzle_gap;
            group = nozzle;
            if (nozzle != TimelineFilament::Nozzle::None)
                paint.text(font, CanvasUi::Point(a.overview.left, y - z.nozzle_letter_raise), t.muted_foreground,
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
        const float swatch_left = c.left - z.track_swatch_gap;
        CanvasUi::draw_swatch(paint, CanvasUi::Rect(swatch_left, y, swatch_left + z.track, y + z.track), sample, t.card);
        paint.fill_rect(CanvasUi::Rect(c.left, y, c.right, y + z.track), t.secondary);
        // A colour as light as the track behind it keeps an outline, as a swatch does.
        const bool outlined = CanvasUi::contrast_ratio(color, t.secondary) < 3.f;
        std::optional<size_t> run;
        for (size_t l = 0; l <= m_model.layers_count(); ++l) {
            const bool prints = l < m_model.layers_count() && m_model.layer_prints_filament(l, f);
            if (prints && !run)
                run = l;
            if (!prints && run) {
                const float          left = std::round(x_of(m_model.layer_start(*run)));
                const CanvasUi::Rect seg(left, y, std::max(left + 1.f, std::round(x_of(m_model.layer_end(l - 1)))), y + z.track);
                paint.fill_rect(seg, color);
                if (outlined)
                    paint.stroke_rect(seg, t.contrast_outline, metrics().outline);
                run.reset();
            }
        }
        y += z.track_pitch;
    }
    return y - z.track_pitch + z.track;
}

} // namespace GUI
} // namespace Slic3r
