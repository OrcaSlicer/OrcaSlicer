#include "PreviewTimeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <vector>

#include "CanvasUi/Context.hpp"
#include "CanvasUi/Font.hpp"
#include "CanvasUi/Input.hpp"
#include "CanvasUi/Metrics.hpp"
#include "CanvasUi/Paint.hpp"
#include "CanvasUi/Theme.hpp"
#include "CanvasUi/Tokens.hpp"
#include "CanvasUi/Tooltip.hpp"
#include "CanvasUi/Types.hpp"
#include "CanvasUi/Zone.hpp"
#include "I18N.hpp"
#include "LegendText.hpp"
#include "PreviewPanelParts.hpp"
#include "PreviewTimelineParts.hpp"
#include "Shortcuts.hpp"
#include "TimelineMarks.hpp"
#include "TimelineModel.hpp"
#include "format.hpp"

namespace Slic3r {
namespace GUI {

using namespace timeline_parts;

void PreviewTimeline::draw_ribbon(const Areas& a)
{
    const CanvasUi::Rect& r      = a.ribbon;
    const double          offset = ribbon_offset();
    // What stands over the ribbon is drawn after it, out of its clip: the marks of the layers and the start of the range.
    std::vector<RibbonEdge> marks;
    std::optional<float>    in_x;
    {
        const CanvasUi::Painter::Clip clip(CanvasUi::Painter::current(), r);
        const size_t first = m_model.layer_of(m_scale.move_at_x(offset));
        const size_t last  = m_model.layer_of(m_scale.move_at_x(offset + double(r.width())));
        float        last_label_right = -1e9f;
        for (size_t l = first; l <= last && l < m_model.layers_count(); ++l)
            draw_clip(a, l, last_label_right, marks, in_x);
    }
    draw_ribbon_overlay(a, marks, in_x);
    ribbon_input(a, in_x);
}

// A layer: its number on the left and its time on the right when both fit, a strip of its line types and of its filaments, the
// ticks of its moves when they are wide enough, the hatch before the In point.
void PreviewTimeline::draw_clip(const Areas& a, size_t l, float& last_label_right, std::vector<RibbonEdge>& marks, std::optional<float>& in_x)
{
    const CanvasUi::Theme&   t      = theme();
    const CanvasUi::Metrics& m      = metrics();
    const TimelineSizes&     z      = m_sizes;
    const CanvasUi::Painter  paint  = CanvasUi::Painter::current();
    const CanvasUi::Rect&    r      = a.ribbon;
    const double             offset = ribbon_offset();
    const double             now    = playhead_time();
    const CanvasUi::Font     font   = ui().caption_font();
    const float              radius = m.px(CanvasUi::Radius::sm);
    const CanvasUi::Pointer  mouse  = CanvasUi::pointer();
    const float left  = std::round(r.left + float(m_scale.layer_x(l) - offset));
    const float right = std::round(r.left + float(m_scale.layer_x(l) + m_scale.layer_width(l) - offset));
    const CanvasUi::Rect clip_rect(left + z.inset, r.top, right - z.inset, r.bottom);
    const bool before  = l < m_position.in_layer();
    const bool after   = l > playhead_layer();
    const bool current = l == playhead_layer();
    paint.fill_rect(clip_rect, after ? CanvasUi::faded(t.secondary, TimelineSizes::CLIP_AFTER_ALPHA) : t.secondary, radius);
    // The clip under the pointer, as the last frame found it, takes the hover of what is clicked.
    if (m_ribbon_hovered && m_drag == Drag::None && mouse.pos.x >= left && mouse.pos.x < right)
        paint.fill_rect(clip_rect, t.accent, radius);
    if (before)
        paint.hatch(clip_rect, CanvasUi::faded(t.muted_foreground, TimelineSizes::HATCH_ALPHA), z.hatch_step, m.outline);
    paint.stroke_rect(clip_rect, current ? t.primary_strong : t.border, m.outline, radius);

    const float  strip_top  = r.bottom - z.inset - z.strip - z.inset;
    const size_t first_move = m_model.layer_first_move(l);
    const auto   span_rect  = [&](const TimelineSpan& span, float top, float height) {
        const float sl = r.left + float(m_scale.move_x(span.first_move) - offset);
        const float sr = r.left + float(m_scale.move_x(span.end_move - 1) + m_scale.move_width(span.end_move - 1) - offset);
        return CanvasUi::Rect(std::max(sl, clip_rect.left + z.inset), top, std::min(sr, clip_rect.right - z.inset), top + height);
    };
    const auto   shade      = [&](CanvasUi::Color color, const TimelineSpan& span) {
        if (before)
            return CanvasUi::faded(t.muted_foreground, TimelineSizes::SPAN_BEFORE_ALPHA);
        return after || m_model.move_start(span.first_move) >= now ? CanvasUi::faded(color, TimelineSizes::SPAN_AFTER_ALPHA) : color;
    };
    for (const TimelineSpan& span : m_model.role_spans(l))
        if (span.value < m_role_colors.size())
            paint.fill_rect(span_rect(span, strip_top, z.strip), shade(m_role_colors[span.value], span));
    if (shows_filaments()) {
        const float tools_top = strip_top - z.inset - z.tools;
        for (const TimelineSpan& span : m_model.filament_spans(l)) {
            const TimelineFilament* info = filament(span.value);
            paint.fill_rect(span_rect(span, tools_top, z.tools), shade(info != nullptr ? info->color : t.muted_foreground, span));
        }
    }
    if (m_scale.layer_shows_moves(l) && m_scale.move_width(first_move) >= z.move_tick) {
        const float division_top = strip_top - z.move_tick - (shows_filaments() ? z.tools + z.inset : 0.f);
        for (size_t mv = first_move; mv <= m_model.layer_last_move(l); ++mv) {
            const float x = std::round(r.left + float(m_scale.move_x(mv) - offset));
            if (x < r.left || x > r.right)
                continue;
            paint.line(CanvasUi::Point(x, division_top), CanvasUi::Point(x, division_top + z.move_tick), t.muted_foreground, m.outline);
        }
    }
    const std::string label    = std::to_string(l + 1);
    const std::string duration = legend_time(float(m_model.layer_duration(l)), translated_legend_units());
    const float       lw       = font.width(label);
    const float       dw       = font.width(duration);
    const float       text_y   = r.top + z.inset + z.text_top;
    float names_left = left + z.number_pad;
    // On a hatched clip, a text keeps the clip's colour under it, so that the lines do not cut it.
    const auto under_text = [&](float x, float width) {
        if (before)
            paint.fill_rect(CanvasUi::Rect(x - z.inset, text_y, x + width + z.inset, text_y + std::round(font.size())), t.secondary, radius);
    };
    if (current || (left + z.number_pad > last_label_right && lw + 2.f * z.number_pad < right - left)) {
        under_text(left + z.number_pad, lw);
        paint.text(font, CanvasUi::Point(left + z.number_pad, text_y), current ? t.primary_strong : t.foreground, label);
        last_label_right = left + z.number_pad + lw + z.number_pad;
        names_left       = last_label_right;
    }
    float names_right = right - z.number_pad;
    if (lw + dw + 3.f * z.number_pad < right - left) {
        under_text(right - z.number_pad - dw, dw);
        paint.text(font, CanvasUi::Point(right - z.number_pad - dw, text_y), t.inactive_foreground, duration);
        names_right -= dw + z.number_pad;
    }
    // Zoomed to its moves, a layer names its line types over their parts of the strip, where a name fits.
    if (m_scale.layer_shows_moves(l))
        for (const TimelineSpan& span : m_model.role_spans(l)) {
            if (span.value >= m_role_names.size())
                continue;
            const CanvasUi::Rect part = span_rect(span, strip_top, z.strip);
            const std::string&   name = m_role_names[span.value];
            const float          x    = std::max(part.left, names_left);
            if (x + font.width(name) + z.number_pad <= std::min(part.right, names_right)) {
                paint.text(font, CanvasUi::Point(x, text_y), t.muted_foreground, name);
                names_left = x + font.width(name) + z.number_pad;
            }
        }
    const auto mark = m_marks.at(l);
    if (m_marks.has(mark))
        marks.push_back({left + z.inset, mark});
    if (l == m_position.in_layer())
        in_x = left + z.inset;
}

// The playhead with its label over the ribbon, so that the numbers of the clips stay readable, the marks on the edges of
// their clips with their glyphs over the ribbon, and the bracket of the In point.
void PreviewTimeline::draw_ribbon_overlay(const Areas& a, const std::vector<RibbonEdge>& marks, const std::optional<float>& in_x)
{
    const CanvasUi::Theme&  t      = theme();
    const TimelineSizes&    z      = m_sizes;
    const CanvasUi::Painter paint  = CanvasUi::Painter::current();
    const CanvasUi::Rect&   r      = a.ribbon;
    const CanvasUi::Font    font   = ui().caption_font();
    const size_t            layer  = playhead_layer();
    const float             radius = metrics().px(CanvasUi::Radius::sm);
    const float             center = std::round(r.left + 0.5f * r.width());
    // TRN The label of the playhead on the preview timeline: its layer and height, as "96 · 19.20".
    const std::string label   = format(_u8L("%1% · %2%"), layer + 1, layer_z_text(layer_z(layer)));
    const float       glyph_r = z.glyph_radius;
    // Inside the gap over the ribbon, whole pixels from the overview above it.
    const float       lh      = std::round(font.size()) + 2.f * z.label_lift;
    const float       text_lw = std::round(font.width(label) + z.label_pad);
    // A mark whose glyph the label would cover takes a place in the label, before the number.
    const auto covered = [&](float x, float width) { return std::abs(x - center) < 0.5f * width + glyph_r; };
    std::optional<RibbonEdge> inside;
    for (const RibbonEdge& edge : marks)
        if (covered(edge.x, text_lw + 2.f * glyph_r + z.glyph_gap))
            inside = edge;
    const float glyph_w = inside ? 2.f * glyph_r + z.glyph_gap : 0.f;
    const float lw      = text_lw + glyph_w;
    const CanvasUi::Rect pill(std::round(center - 0.5f * lw), r.top - lh - z.label_lift, std::round(center - 0.5f * lw) + lw, r.top - z.label_lift);
    // A mark's line on the playhead's would hide it; its glyph in the label tells of it.
    for (const RibbonEdge& edge : marks)
        if (std::abs(edge.x - center) >= z.stroke + z.playhead)
            paint.line(CanvasUi::Point(edge.x, r.top - z.mark_line_top), CanvasUi::Point(edge.x, r.bottom),
                       CanvasUi::contrast_ratio(m_marks.color(edge.mark), t.card) >= 3.f ? m_marks.color(edge.mark) : CanvasUi::outline_on(t, t.card), z.stroke);
    draw_playhead_line(paint, t.primary_strong, center, pill.bottom, r.bottom, z.playhead);
    paint.fill_rect(pill, t.tooltip, radius);
    if (inside)
        draw_mark(CanvasUi::Point(pill.left + z.label_side + glyph_r, pill.top + 0.5f * lh), inside->mark->type, m_marks.color(inside->mark), glyph_r, t.tooltip);
    paint.text(font, CanvasUi::Point(pill.left + z.label_side + glyph_w, std::round(pill.top + 0.5f * (lh - font.size()))), t.tooltip_foreground, label);
    for (const RibbonEdge& edge : marks)
        if (!inside || edge.mark != inside->mark)
            draw_mark(CanvasUi::Point(edge.x, r.top - z.glyph_lift), edge.mark->type, m_marks.color(edge.mark), glyph_r);
    if (in_x && m_position.in_layer() > 0)
        draw_bracket(paint, t.primary_strong, std::round(*in_x), r.top, r.bottom, z.arm, z.stroke);
}

// The bracket of the In point drags to the edge of a clip; a press elsewhere jumps, a drag scrolls the ribbon under the
// playhead, a double click shows the layer alone, the context click opens the menu of the layer.
void PreviewTimeline::ribbon_input(const Areas& a, const std::optional<float>& in_x)
{
    const CanvasUi::Rect&   r      = a.ribbon;
    const double            offset = ribbon_offset();
    const CanvasUi::Pointer mouse  = CanvasUi::pointer();
    if (in_x && m_position.in_layer() > 0) {
        const float               x       = std::round(*in_x);
        const CanvasUi::ZoneState bracket = CanvasUi::zone("##ribbon_bracket", CanvasUi::Rect(x - 0.5f * m_sizes.target, r.top, x + 0.5f * m_sizes.target, r.bottom),
                                                           CanvasUi::Cursor::ResizeHorizontal);
        if (bracket.hovered && m_drag == Drag::None)
            CanvasUi::tooltip_for("##ribbon_bracket_tip", _u8L("Start of the shown layers"), key(Shortcut::TimelineSetIn));
        if (bracket.pressed && m_drag == Drag::None)
            m_drag = Drag::RibbonBracket;
    }
    if (m_drag == Drag::RibbonBracket) {
        if (mouse.held) {
            const double at    = offset + double(mouse.pos.x - r.left);
            size_t       layer = m_model.layer_of(m_scale.move_at_x(at));
            if (layer + 1 < m_model.layers_count() && at > m_scale.layer_x(layer) + 0.5 * m_scale.layer_width(layer))
                ++layer;
            change_position([&] { m_position.set_in_layer(m_model, layer); });
        } else
            m_drag = Drag::None;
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
        if (std::abs(dx) >= m_sizes.drag_threshold)
            m_drag_moved = true;
        if (m_drag_moved) {
            const double center_x = m_drag_start_offset + 0.5 * double(r.width()) - double(dx);
            jump(snapped(m_scale.move_at_x(center_x)));
        }
    }
    if (m_drag == Drag::Ribbon && !mouse.held) {
        if (!m_drag_moved)
            jump(snapped(m_scale.move_at_x(offset + double(mouse.pos.x - r.left))));
        m_drag = Drag::None;
    }
    if (z.hovered && m_drag == Drag::None)
        ribbon_tooltip(under);
    if (mouse.context_pressed && z.hovered && m_marks.editable()) {
        m_menu_layer     = under;
        m_menu_anchor    = mouse.pos;
        m_requested.layer_menu = true;
    }
}

// The number, height and time of the layer, then the line types that take the most of its time.
void PreviewTimeline::ribbon_tooltip(size_t layer)
{
    const auto   units    = translated_legend_units();
    const double duration = m_model.layer_duration(layer);
    const auto   times    = m_model.role_times(layer);
    std::string  shares;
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
    std::string tip = layer_text(layer, layer_z(layer)) + " · " + legend_time(float(duration), units);
    if (!shares.empty())
        tip += "\n" + shares;
    // TRN The last line of the tooltip of a layer on the ribbon of the preview timeline.
    tip += "\n" + _u8L("Double-click: one layer only");
    CanvasUi::tooltip_for("##ribbon_tip", tip);
}

} // namespace GUI
} // namespace Slic3r
