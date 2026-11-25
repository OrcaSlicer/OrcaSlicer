#include "PreviewTimeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/CustomGCode.hpp"

#include "CanvasUi/Availability.hpp"
#include "CanvasUi/Button.hpp"
#include "CanvasUi/Context.hpp"
#include "CanvasUi/Field.hpp"
#include "CanvasUi/Font.hpp"
#include "CanvasUi/FontMeasure.hpp"
#include "CanvasUi/Icons.hpp"
#include "CanvasUi/Layout.hpp"
#include "CanvasUi/Measure.hpp"
#include "CanvasUi/Menu.hpp"
#include "CanvasUi/MenuPopup.hpp"
#include "CanvasUi/Metrics.hpp"
#include "CanvasUi/NumberField.hpp"
#include "CanvasUi/Paint.hpp"
#include "CanvasUi/Popover.hpp"
#include "CanvasUi/Slider.hpp"
#include "CanvasUi/Swatch.hpp"
#include "CanvasUi/TextField.hpp"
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

namespace {

// A piece of a value, in its face and colour: the number in bold, what follows it in the secondary colour.
struct Part
{
    std::string     text;
    CanvasUi::Font  font;
    CanvasUi::Color color;
};

float parts_width(const std::vector<Part>& parts)
{
    float width = 0.f;
    for (const Part& part : parts)
        width += part.font.width(part.text);
    return width;
}

std::string nozzle_name(TimelineFilament::Nozzle nozzle)
{
    switch (nozzle) {
    case TimelineFilament::Nozzle::Left: return _u8L("Left nozzle");
    case TimelineFilament::Nozzle::Right: return _u8L("Right nozzle");
    default: return {};
    }
}

// TRN The caption over the print time of the playhead on the preview timeline.
std::string time_caption() { return _u8L("Time"); }
// TRN The caption over the layer of the playhead on the preview timeline.
std::string layer_caption() { return _u8L("Layer"); }
// TRN The caption over the move of the playhead in its layer on the preview timeline.
std::string move_caption() { return _u8L_CONTEXT("Move", "Timeline"); }
// TRN The caption over the filament of the move of the playhead on the preview timeline: its colour, number and material.
std::string filament_caption() { return _u8L("Filament"); }
// TRN The caption over the range of layers shown in the preview, on the timeline.
std::string range_caption() { return _u8L("Layers"); }
// TRN A button of the preview timeline: opens the menu of the marks it adds before the layer of the playhead.
std::string add_mark_label() { return _u8L("Add mark"); }
// xgettext:no-c-format, no-boost-format
// TRN The share of the print time up to the playhead on the preview timeline, as "21%".
std::string percent_text(long percent) { return format(_u8L("%1%%%"), percent); }

bool icon_button(const char* id, CanvasUi::Icon glyph, const std::string& tip, const std::string& shortcut, bool on = false, bool open = false)
{
    CanvasUi::ButtonOptions options;
    options.size    = CanvasUi::ButtonSize::Icon;
    options.variant = CanvasUi::ButtonVariant::Ghost;
    options.icon    = glyph;
    options.tooltip = tip;
    options.key     = shortcut;
    options.on      = on;
    options.open    = open;
    return CanvasUi::button(id, "", options);
}

// A value that takes a click, over its caption and its line: the hover and the press show on it, and the hand over it.
CanvasUi::ZoneState value_zone(float caption_y, float value_bottom, float pad, const char* id, float x, float width, bool open)
{
    const CanvasUi::Rect      rect(std::round(x) - pad, caption_y - pad, std::round(x + width) + pad, std::round(value_bottom) + pad);
    const CanvasUi::ZoneState z = CanvasUi::zone(id, rect, CanvasUi::Cursor::Pointer);
    CanvasUi::Painter::current().surface(rect, metrics().icon_button_radius, z.hovered, z.held, open);
    return z;
}

} // namespace

std::string PreviewTimeline::filament_rest(uint8_t id) const
{
    const TimelineFilament* info = filament(id);
    std::string             rest = info != nullptr && !info->type.empty() ? " · " + info->type : std::string();
    if (info != nullptr && info->nozzle != TimelineFilament::Nozzle::None)
        rest += " · " + nozzle_name(info->nozzle);
    return rest;
}

PreviewTimeline::RowLayout PreviewTimeline::row_layout(const Areas& a) const
{
    const CanvasUi::Metrics&    m       = metrics();
    const TimelineSizes&        z       = m_sizes;
    const CanvasUi::Font        regular = ui().regular_font();
    const CanvasUi::Font        bold    = ui().bold_font();
    const CanvasUi::Font        caption = ui().caption_font();
    const CanvasUi::FontMeasure measure(regular);
    const size_t                layers  = m_model.layers_count();
    const auto                  units   = translated_legend_units();
    const double                total   = m_model.total_time();
    const float                 side    = m.icon_button;
    const float                 gap     = m.icon_button_gap;
    RowLayout                   l{};

    // Every value stands in a slot as wide as the widest it takes in this print, so that nothing moves as the playhead does.
    float widest_time = 0.f;
    for (const double sec : {total, 59.0, 3599.0, 86399.0})
        if (sec <= total)
            widest_time = std::max(widest_time, bold.width(legend_time(float(sec), units)));
    const auto slot = [&](const std::string& cap, float value) { return std::max(caption.width(cap), value); };
    l.time_full  = slot(time_caption(), widest_time + regular.width(" / ") + regular.width(legend_time(float(total), units)) +
                                         regular.width(" · " + percent_text(100)));
    l.time_short = slot(time_caption(), bold.width(percent_text(100)));
    l.layer      = slot(layer_caption(), bold.width(std::to_string(layers)) + regular.width(" / " + std::to_string(layers)) + z.glyph_box +
                                             z.glyph_slot_gap);
    l.z          = slot("Z", bold.width(layer_z_text(m_z_max)) + regular.width(" " + _u8L("mm")));
    l.move       = slot(move_caption(), bold.width(std::to_string(m_moves_max)) + regular.width(" / " + std::to_string(m_moves_max)));
    l.filament_full = l.filament_short = 0.f;
    if (shows_filaments()) {
        for (const uint8_t f : m_model.filaments()) {
            const float number = bold.width(std::to_string(f + 1));
            l.filament_short       = std::max(l.filament_short, slot(filament_caption(), z.swatch + z.swatch_gap + number));
            l.filament_full        = std::max(l.filament_full, slot(filament_caption(), z.swatch + z.swatch_gap + number + regular.width(filament_rest(f))));
        }
    }
    CanvasUi::ButtonOptions add;
    add.size    = CanvasUi::ButtonSize::Sm;
    add.icon    = CanvasUi::Icon::Plus;
    add.opens_popup = true;
    l.add       = std::round(CanvasUi::button_width(m, measure, add_mark_label(), add));
    l.range     = slot(range_caption(), bold.width(std::to_string(layers) + "–" + std::to_string(layers)) + z.chevron);
    CanvasUi::ButtonOptions speed;
    speed.size    = CanvasUi::ButtonSize::Sm;
    speed.opens_popup = true;
    l.speed       = std::round(CanvasUi::button_width(m, measure, speed_label(1000.0), speed));

    // What stays in the row however narrow it is, then what goes into the overflow menu, the last kept going first.
    const float left_min   = 2.f * (side + gap) + side + z.play_grow + gap;
    const float right_min  = 2.f * (side + gap) + l.range + gap;
    const float filament_min  = shows_filaments() ? l.filament_short + z.stat_gap : 0.f;
    const float center_min = l.time_short + l.layer + l.z + l.move + filament_min + 4.f * z.stat_gap + l.add;
    float       room       = a.row.width() - left_min - right_min - center_min - 2.f * z.zone_gap;
    const auto  keep       = [&room](float w) {
        if (room < w) {
            room = -1.f;
            return false;
        }
        room -= w;
        return true;
    };
    l.show_speed       = keep(l.speed + gap);
    l.show_steps       = keep(2.f * (side + gap));
    l.show_time_full   = keep(l.time_full - l.time_short);
    l.show_filament_full   = !shows_filaments() || keep(l.filament_full - l.filament_short);
    l.show_snap        = keep(side + gap);
    l.show_zoom        = !m_collapsed && keep(3.f * (side + gap));
    l.show_zoom_slider = l.show_zoom && keep(m.slider_width + gap);

    const float block = caption.size() + z.caption_gap + regular.size();
    l.caption_y       = std::round(a.row.top + 0.5f * (a.row.height() - block));
    l.value_y         = std::round(l.caption_y + caption.size() + z.caption_gap);
    return l;
}

void PreviewTimeline::draw_transport(const Areas& a)
{
    const RowLayout l = row_layout(a);
    m_overflowed      = {!l.show_speed, !l.show_steps, !l.show_snap, !m_collapsed && !l.show_zoom};
    const float right = draw_view_zone(a, l);
    const float left  = draw_actions_zone(a, l);
    draw_readings_zone(a, l, left, right);
}

// From the right: collapse, the overflow menu, the zoom of the ribbon, snapping and the range shown. Returns the left edge
// of the range's hover.
float PreviewTimeline::draw_view_zone(const Areas& a, const RowLayout& l)
{
    const CanvasUi::Metrics& m       = metrics();
    const CanvasUi::Theme&   t       = theme();
    const TimelineSizes&     z       = m_sizes;
    const CanvasUi::Painter  paint   = CanvasUi::Painter::current();
    const CanvasUi::Font     regular = ui().regular_font();
    const CanvasUi::Font     bold    = ui().bold_font();
    const CanvasUi::Font     caption = ui().caption_font();
    const float              side    = m.icon_button;
    const float              gap     = m.icon_button_gap;
    const float              top     = std::round(a.row.top + 0.5f * (a.row.height() - side));
    const size_t             layer   = playhead_layer();
    const bool               overflow = m_overflowed.speed || m_overflowed.steps || m_overflowed.snap || m_overflowed.zoom;

    float      right      = a.row.right;
    const auto from_right = [&](float w) {
        right -= w;
        CanvasUi::place(CanvasUi::Point(right, top));
    };
    from_right(side);
    if (icon_button("##collapse", m_collapsed ? CanvasUi::Icon::ChevronUp : CanvasUi::Icon::ChevronDown,
                    m_collapsed ? _u8L("Show the ribbon") : _u8L("Hide the ribbon"), "")) {
        m_collapsed        = !m_collapsed;
        m_settings_changed = true;
    }
    if (overflow) {
        from_right(side + gap);
        if (icon_button("##overflow", CanvasUi::Icon::Ellipsis, _u8L("More"), "", false, m_overflow_open))
            m_requested.overflow = true;
        m_overflow_anchor = CanvasUi::Point(right, a.row.top);
    }
    if (l.show_zoom) {
        from_right(side + gap);
        // TRN A button of the preview timeline: zooms the ribbon so that the layer of the playhead fills it.
        if (icon_button("##fit_layer", CanvasUi::Icon::MoveHorizontal, _u8L("Fit the layer"), ""))
            fit_layer();
        from_right(side + gap);
        if (icon_button("##zoom_in", CanvasUi::Icon::Plus, _u8L("Zoom in"), ""))
            zoom_by(ZOOM_STEP);
        if (l.show_zoom_slider) {
            right -= m.slider_width + gap;
            CanvasUi::place(CanvasUi::Point(right, std::round(a.row.top + 0.5f * (a.row.height() - CanvasUi::slider_height(m)))));
            float                   fraction = zoom_fraction();
            CanvasUi::SliderOptions zoom;
            zoom.tooltip = _u8L("Zoom of the ribbon");
            if (CanvasUi::slider("##zoom", fraction, 0.f, 1.f, zoom))
                set_zoom_fraction(fraction);
        }
        from_right(side + gap);
        if (icon_button("##zoom_out", CanvasUi::Icon::Minus, _u8L("Zoom out"), ""))
            zoom_by(1.0 / ZOOM_STEP);
    }
    if (l.show_snap) {
        from_right(side + gap);
        // TRN A toggle of the preview timeline: the playhead and the range start stick to the ends of layers.
        if (icon_button("##snap", CanvasUi::Icon::Magnet, _u8L("Snap to layers"), "", m_snap))
            toggle_snap();
    }

    // The hover of the range reaches the pad past it; the gap keeps it off the snap button.
    const float pad = z.value_pad;
    right -= l.range + gap + pad;
    const bool        open  = m_range_open;
    // TRN The range of layers shown in the preview under the caption "Layers" on the timeline: "21–96".
    const std::string value = m_position.in_layer() == layer ? std::to_string(layer + 1) : format(_u8L("%1%–%2%"), m_position.in_layer() + 1, layer + 1);
    const float       value_w = bold.width(value) + z.chevron;
    const float       content = std::max(value_w, caption.width(range_caption()));
    const CanvasUi::Rect rect(std::round(right) - pad, l.caption_y - pad, std::round(right + content) + pad, std::round(l.value_y + regular.size()) + pad);
    const CanvasUi::ZoneState zone = CanvasUi::zone("##range", rect, CanvasUi::Cursor::Pointer);
    paint.surface(rect, m.icon_button_radius, zone.hovered, zone.held, open);
    const bool tinted = open || zone.hovered || zone.held;
    paint.text(caption, CanvasUi::Point(right, l.caption_y), CanvasUi::muted_text(t, tinted), range_caption());
    paint.text(bold, CanvasUi::Point(right, l.value_y), t.foreground, value);
    paint.icon(CanvasUi::Icon::ChevronDown, CanvasUi::Point(right + value_w - 0.5f * z.chevron, l.value_y + 0.5f * regular.size()), z.chevron,
               CanvasUi::muted_text(t, tinted));
    if (zone.hovered && !zone.held && !open)
        CanvasUi::tooltip_for("##range_tip", _u8L("Shown layers"));
    if (zone.released && !open) {
        m_range_from      = std::to_string(m_position.in_layer() + 1);
        m_range_single    = m_position.single_layer();
        m_range_to        = std::to_string(layer + 1);
        m_range_anchor    = CanvasUi::Rect(rect.left, a.row.top, std::round(right + l.range) + pad, a.row.bottom);
        m_requested.range = true;
    }
    return right;
}

// From the left: the steps, playback and its speed. Returns where they end.
float PreviewTimeline::draw_actions_zone(const Areas& a, const RowLayout& l)
{
    const CanvasUi::Metrics& m         = metrics();
    const float              side      = m.icon_button;
    const float              gap       = m.icon_button_gap;
    const float              play_side = side + m_sizes.play_grow;
    const float              top       = std::round(a.row.top + 0.5f * (a.row.height() - side));
    float                    x         = a.row.left;
    const auto at = [&](float w) {
        CanvasUi::place(CanvasUi::Point(std::round(x), top));
        x += w;
    };
    at(side + gap);
    // TRN A button of the preview timeline: moves the playhead to the last move of the layer below.
    if (icon_button("##layer_back", CanvasUi::Icon::SkipBack, _u8L("Previous layer"), key(Shortcut::LayerSliderDown)))
        step_layers(-1);
    if (l.show_steps) {
        at(side + gap);
        // TRN A button of the preview timeline: moves the playhead one move back.
        if (icon_button("##move_back", CanvasUi::Icon::ChevronLeft, _u8L("Previous move"), key(Shortcut::MovesSliderLeft)))
            step_moves(-1);
    }
    CanvasUi::place(CanvasUi::Point(std::round(x), std::round(a.row.top + 0.5f * (a.row.height() - play_side))));
    x += play_side + gap;
    CanvasUi::ButtonOptions play;
    play.size    = CanvasUi::ButtonSize::Icon;
    play.variant = CanvasUi::ButtonVariant::Default;
    play.width   = play_side;
    play.icon    = m_playback.playing() ? CanvasUi::Icon::Stop : CanvasUi::Icon::Play;
    play.tooltip = m_playback.playing() ? _u8L("Stop") : _u8L("Play");
    play.key     = key(Shortcut::TimelinePlay);
    if (CanvasUi::button("##play", "", play))
        toggle_playback();
    if (l.show_steps) {
        at(side + gap);
        // TRN A button of the preview timeline: moves the playhead one move forward.
        if (icon_button("##move_forward", CanvasUi::Icon::ChevronRight, _u8L("Next move"), key(Shortcut::MovesSliderRight)))
            step_moves(1);
    }
    at(side + gap);
    if (icon_button("##layer_forward", CanvasUi::Icon::SkipForward, _u8L("Next layer"), key(Shortcut::LayerSliderUp)))
        step_layers(1);
    if (l.show_speed) {
        const float          height    = CanvasUi::button_height(m, CanvasUi::ButtonSize::Sm);
        const float          speed_top = std::round(a.row.top + 0.5f * (a.row.height() - height));
        CanvasUi::place(CanvasUi::Point(std::round(x), speed_top));
        const CanvasUi::Rect anchor(x, a.row.top, x + l.speed, a.row.bottom);
        CanvasUi::ButtonOptions options;
        options.size    = CanvasUi::ButtonSize::Sm;
        options.variant = CanvasUi::ButtonVariant::Ghost;
        options.opens_popup = true;
        options.width   = l.speed;
        options.open    = CanvasUi::popup_open("##timeline_speed");
        options.tooltip = _u8L("Playback speed");
        if (CanvasUi::button("##speed", speed_label(m_playback.speed()), options))
            CanvasUi::open_popup("##timeline_speed");
        draw_speed_menu(anchor);
        x += l.speed + gap;
    }
    return x - m.icon_button_gap;
}

// What the playhead reads, centred between the actions and the view, then the button that adds a mark.
void PreviewTimeline::draw_readings_zone(const Areas& a, const RowLayout& l, float left, float right)
{
    const CanvasUi::Theme&  t       = theme();
    const TimelineSizes&    z       = m_sizes;
    const CanvasUi::Painter paint   = CanvasUi::Painter::current();
    const CanvasUi::Font    regular = ui().regular_font();
    const CanvasUi::Font    bold    = ui().bold_font();
    const CanvasUi::Font    caption = ui().caption_font();
    const CanvasUi::Color   muted   = t.muted_foreground;
    const auto              units   = translated_legend_units();
    const double            total   = m_model.total_time();
    const long              percent = total > 0.0 ? std::lround(100.0 * playhead_time() / total) : 0;

    const float time_w    = l.show_time_full ? l.time_full : l.time_short;
    const float filament_w    = shows_filaments() ? (l.show_filament_full ? l.filament_full : l.filament_short) + z.stat_gap : 0.f;
    const float center_w  = time_w + l.layer + l.z + l.move + filament_w + 4.f * z.stat_gap + l.add;
    const float free_left = left + z.zone_gap;
    float       cx        = std::round(free_left + std::max(0.f, 0.5f * (right - z.zone_gap - free_left - center_w)));
    const CanvasUi::ItemClip clip(CanvasUi::Rect(free_left, a.row.top, std::max(free_left, right - z.zone_gap), a.row.bottom));
    const auto draw_value = [&](float x, const std::vector<Part>& parts) {
        for (const Part& part : parts) {
            paint.text(part.font, CanvasUi::Point(x, l.value_y), part.color, part.text);
            x += part.font.width(part.text);
        }
    };

    paint.text(caption, CanvasUi::Point(cx, l.caption_y), muted, time_caption());
    if (l.show_time_full)
        draw_value(cx, {{legend_time(float(playhead_time()), units), bold, t.foreground},
                        {" / " + legend_time(float(total), units) + " · " + percent_text(percent), regular, muted}});
    else
        draw_value(cx, {{percent_text(percent), bold, t.foreground}});
    cx += time_w + z.stat_gap;

    draw_layer_reading(a, l, cx);
    cx += l.layer + z.stat_gap;

    paint.text(caption, CanvasUi::Point(cx, l.caption_y), muted, "Z");
    draw_value(cx, {{layer_z_text(layer_z(playhead_layer())), bold, t.foreground}, {" " + _u8L("mm"), regular, muted}});
    cx += l.z + z.stat_gap;

    {
        const std::vector<Part> parts{{std::to_string(playhead_move_in_layer()), bold, t.foreground},
                                      {" / " + std::to_string(moves_in_playhead_layer()), regular, muted}};
        const bool                open = m_jump_open && m_jump_to_move;
        const CanvasUi::ZoneState zone = value_zone(l.caption_y, l.value_y + regular.size(), z.value_pad, "##move_value", cx,
                                                    std::max(parts_width(parts), caption.width(move_caption())), open);
        const bool                tinted = open || zone.hovered || zone.held;
        paint.text(caption, CanvasUi::Point(cx, l.caption_y), CanvasUi::muted_text(t, tinted), move_caption());
        draw_value(cx, {parts[0], {parts[1].text, regular, CanvasUi::muted_text(t, tinted)}});
        if (zone.hovered && !zone.held && !open)
            CanvasUi::tooltip_for("##move_value_tip", _u8L("Jump to move"));
        if (zone.released) {
            m_jump_anchor_x = cx;
            open_jump_to_move();
        }
    }
    cx += l.move + z.stat_gap;

    if (shows_filaments()) {
        const uint8_t           f    = m_model.move_filament(m_position.playhead());
        const TimelineFilament* info = filament(f);
        paint.text(caption, CanvasUi::Point(cx, l.caption_y), muted, filament_caption());
        const float sy = std::round(l.value_y + 0.5f * regular.size() - 0.5f * z.swatch);
        CanvasUi::Swatch sample;
        sample.color = info != nullptr ? info->color : t.muted_foreground;
        CanvasUi::draw_swatch(paint, CanvasUi::Rect(cx, sy, cx + z.swatch, sy + z.swatch), sample, t.card);
        std::vector<Part> parts{{std::to_string(f + 1), bold, t.foreground}};
        if (l.show_filament_full && info != nullptr)
            parts.push_back({filament_rest(f), regular, muted});
        draw_value(cx + z.swatch + z.swatch_gap, parts);
        cx += filament_w;
    }

    draw_add_mark_button(l, cx, std::round(a.row.top + 0.5f * (a.row.height() - CanvasUi::button_height(metrics(), CanvasUi::ButtonSize::Sm))));
}

// The layer of the playhead, a link to the popover that jumps to a layer, and the glyph of its mark.
void PreviewTimeline::draw_layer_reading(const Areas& a, const RowLayout& l, float x)
{
    const CanvasUi::Metrics& m       = metrics();
    const CanvasUi::Theme&   t       = theme();
    const TimelineSizes&     z       = m_sizes;
    const CanvasUi::Painter  paint   = CanvasUi::Painter::current();
    const CanvasUi::Font     regular = ui().regular_font();
    const CanvasUi::Font     bold    = ui().bold_font();
    const CanvasUi::Font     caption = ui().caption_font();
    const size_t             layer   = playhead_layer();
    const std::vector<Part>  parts{{std::to_string(layer + 1), bold, t.foreground}, {" / " + std::to_string(m_model.layers_count()), regular, t.muted_foreground}};
    m_layer_value_x = x;
    const bool                open = m_jump_open && !m_jump_to_move;
    const CanvasUi::ZoneState zone = value_zone(l.caption_y, l.value_y + regular.size(), z.value_pad, "##layer_value", x,
                                                std::max(parts_width(parts), caption.width(layer_caption())), open);
    const bool                tinted = open || zone.hovered || zone.held;
    paint.text(caption, CanvasUi::Point(x, l.caption_y), CanvasUi::muted_text(t, tinted), layer_caption());
    paint.text(bold, CanvasUi::Point(x, l.value_y), t.foreground, parts[0].text);
    paint.text(regular, CanvasUi::Point(x + bold.width(parts[0].text), l.value_y), CanvasUi::muted_text(t, tinted), parts[1].text);
    if (zone.hovered && !zone.held && !open)
        CanvasUi::tooltip_for("##layer_value_tip", _u8L("Jump to layer"), key(Shortcut::GoToLayer));
    if (zone.released)
        open_jump_to_layer();
    const auto here = m_marks.at(layer);
    if (!m_marks.has(here))
        return;
    const float               bx = std::round(x + l.layer - z.glyph_box);
    const float               by = std::round(l.value_y + 0.5f * regular.size() - 0.5f * z.glyph_box);
    const CanvasUi::Rect      box(bx, by, bx + z.glyph_box, by + z.glyph_box);
    const CanvasUi::Color     color = m_marks.color(here);
    const CanvasUi::ZoneState mark  = CanvasUi::zone("##layer_mark", box, CanvasUi::Cursor::Pointer);
    const bool                mark_open = m_mark_open && m_mark_layer == layer;
    const CanvasUi::Color     tint  = mark_open ? CanvasUi::open_fill(t, mark.hovered) :
                                             CanvasUi::state_tint(t, mark.hovered, mark.held).value_or(CanvasUi::faded(color, TimelineSizes::MARK_TINT_ALPHA));
    paint.fill_rect(box, tint, m.px(CanvasUi::Radius::sm));
    if (mark_open)
        paint.stroke_rect(box, t.primary, m.outline, m.px(CanvasUi::Radius::sm));
    draw_mark(CanvasUi::Point(bx + 0.5f * z.glyph_box, by + 0.5f * z.glyph_box), here->type, color, z.glyph_radius, CanvasUi::blend_over(tint, t.card));
    if (mark.hovered && !mark.held && !mark_open)
        // TRN The tooltip of the mark of the layer of the playhead on the preview timeline: the type of the mark, as "Pause: before this layer".
        CanvasUi::tooltip_for("##layer_mark_tip", format(_u8L("%1%: before this layer"), mark_type_name(here->type)));
    if (mark.released)
        open_mark(layer, CanvasUi::Point(box.left, a.row.top));
}

void PreviewTimeline::draw_add_mark_button(const RowLayout& l, float x, float top)
{
    CanvasUi::place(CanvasUi::Point(x, top));
    CanvasUi::ButtonOptions add;
    add.size    = CanvasUi::ButtonSize::Sm;
    add.variant = CanvasUi::ButtonVariant::Ghost;
    add.icon    = CanvasUi::Icon::Plus;
    add.width   = l.add;
    add.opens_popup = true;
    add.open        = m_add_mark_open;
    if (!m_marks.editable())
        add.availability = CanvasUi::Availability{false, m_marks.sequential() ? _u8L("Marks cannot be changed in a print by object.") :
                                                                                _u8L("Marks cannot be changed in a G-code file.")};
    else if (m_marks.has(m_marks.at(playhead_layer())))
        add.availability = CanvasUi::Availability{false, _u8L("This layer already has a mark. Delete it to add another one.")};
    else
        // TRN The tooltip of the button of the preview timeline that adds a mark before the layer of the playhead.
        add.tooltip = _u8L("Add a mark before this layer");
    if (CanvasUi::button("##add_mark", add_mark_label(), add)) {
        m_add_mark_anchor    = CanvasUi::Rect(x, m_areas.row.top, x + l.add, m_areas.row.bottom);
        m_requested.add_mark = true;
    }
}

} // namespace GUI
} // namespace Slic3r
