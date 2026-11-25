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
#include "Shortcuts.hpp"
#include "TickCode.hpp"
#include "TimelineMarks.hpp"
#include "TimelineModel.hpp"
#include "format.hpp"

namespace Slic3r {
namespace GUI {

using namespace CustomGCode;

namespace {

constexpr double SPEEDS[] = {1.0, 10.0, 100.0, 1000.0};

const CanvasUi::Context& ui() { return *CanvasUi::Context::current(); }

std::string key(Shortcut shortcut) { return wxGetApp().shortcuts().display(shortcut); }
const CanvasUi::Theme&   theme() { return ui().theme(); }
const CanvasUi::Metrics& metrics() { return ui().metrics(); }

std::string mark_type_name(Type type)
{
    switch (type) {
    case PausePrint: return _u8L("Pause");
    case ColorChange: return _u8L("Color change");
    case ToolChange: return _u8L("Filament change");
    case Custom: return _u8L("Custom G-code");
    case Template: return _u8L("Template");
    default: return {};
    }
}

std::string trimmed(const std::string& text)
{
    const size_t end = text.find_last_not_of(" \t\r\n");
    return end == std::string::npos ? std::string() : text.substr(0, end + 1);
}

std::string speed_label(double speed)
{
    // TRN The speed of the playback of the print in the preview, as a multiple of real time: "10×".
    return format(_u8L("%1%×"), int(speed));
}

// The division of the time ruler, in one unit when it is round.
std::string ruler_label(double seconds)
{
    const long s = std::lround(seconds);
    if (s == 0)
        return "0";
    if (s % 86400 == 0)
        // TRN Whole days on the time ruler of the preview timeline, as "2d".
        return format(_u8L_CONTEXT("%1%d", "Legend time"), s / 86400);
    if (s % 3600 == 0)
        // TRN Whole hours on the time ruler of the preview timeline, as "3h".
        return format(_u8L_CONTEXT("%1%h", "Legend time"), s / 3600);
    if (s % 60 == 0 && s < 3600)
        // TRN Whole minutes on the time ruler of the preview timeline, as "10m".
        return format(_u8L_CONTEXT("%1%m", "Legend time"), s / 60);
    return legend_time(float(seconds), translated_legend_units());
}

std::string layer_z_text(double z)
{
    char buffer[32];
    std::snprintf(buffer, sizeof(buffer), "%.2f", z);
    return buffer;
}

} // namespace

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
    draw_layer_menu();
    draw_filament_menu();
    draw_overflow_menu();
}

void PreviewTimeline::draw_transport(const Areas& a)
{
    const CanvasUi::Metrics& m       = metrics();
    const CanvasUi::Theme&   t       = theme();
    const CanvasUi::Painter  paint   = CanvasUi::Painter::current();
    const CanvasUi::Font     font    = ui().regular_font();
    const CanvasUi::FontMeasure measure(font);
    const float              side    = m.icon_button;
    const float              gap     = m.icon_button_gap;
    const float              section = m.px(CanvasUi::space<12>());
    const float              text_gap = m.px(CanvasUi::space<8>());
    const float              top     = std::round(a.row.top + 0.5f * (a.row.height() - side));
    const size_t             layer   = playhead_layer();
    const size_t             layers  = m_model.layers_count();

    const auto icon = [&](const char* id, CanvasUi::Icon glyph, const std::string& tip, const std::string& key, bool pressed = false,
                          CanvasUi::Availability availability = {}) {
        CanvasUi::ButtonOptions options;
        options.size         = CanvasUi::ButtonSize::Icon;
        options.variant      = CanvasUi::ButtonVariant::Ghost;
        options.icon         = glyph;
        options.tooltip      = tip;
        options.key          = key;
        options.pressed      = pressed;
        options.availability = std::move(availability);
        return CanvasUi::button(id, "", options);
    };
    const auto text_slot = [&](float x, const std::string& text, float width, const CanvasUi::Color& color) {
        paint.text(font, CanvasUi::Rect(std::round(x), a.row.top, std::round(x) + width, a.row.bottom), color, text);
    };

    const std::string time_text  = legend_time(float(playhead_time()), translated_legend_units()) + " / " +
                                  legend_time(float(m_model.total_time()), translated_legend_units());
    // The widest time up to the total: below each unit's turn, as 59m59s under 1h58m, the time can read wider.
    float time_width = 0.f;
    for (const double t : {m_model.total_time(), 59.0, 3599.0, 86399.0})
        if (t <= m_model.total_time())
            time_width = std::max(time_width, measure.width(legend_time(float(t), translated_legend_units())));
    time_width = 2.f * time_width + measure.width(" / ");
    // TRN The layer of the playhead out of all layers on the preview timeline: "Layer 96 / 150".
    const std::string layer_text  = format(_u8L("Layer %1% / %2%"), layer + 1, layers);
    const float       layer_width = measure.width(format(_u8L("Layer %1% / %2%"), layers, layers));
    const std::string z_text      = "Z " + layer_z_text(layer_z(layer));
    const float       z_width     = measure.width("Z " + layer_z_text(m_z_max));
    // TRN The move of the playhead out of the moves of its layer on the preview timeline: "Move 464 / 554".
    const std::string move_text  = format(_u8L("Move %1% / %2%"), playhead_move_in_layer(), moves_in_playhead_layer());
    const std::string range_text = m_cursor.single_layer() ?
                                       // TRN The single layer shown in the preview: "Layer 96".
                                       format(_u8L("Layer %1%"), layer + 1) :
                                       // TRN The range of layers shown in the preview: "Layers 1–96".
                                       format(_u8L("Layers %1%–%2%"), m_cursor.in_layer() + 1, layer + 1);
    const float range_width = measure.width(format(_u8L("Layers %1%–%2%"), layers, layers));
    const float speed_width = std::round(CanvasUi::button_width(m, measure, speed_label(1000.0), CanvasUi::ButtonSize::Sm));

    // What goes into the overflow menu first, from the right group inwards.
    const float zoom_group  = 3.f * (side + gap) + m.slider_width + gap;
    const float snap_group  = side + gap;
    const float range_group = side + text_gap + gap + range_width + section;
    const float time_group  = time_width + section;
    const float steps_group = 2.f * (side + gap);
    const float speed_group = speed_width + section;
    const float fixed       = 3.f * (side + gap) + section + layer_width + text_gap + z_width + text_gap + 3.f * (side + gap) + section +
                        measure.width(format(_u8L("Move %1% / %2%"), m_moves_max, m_moves_max)) + 2.f * (side + gap);
    // In order: once a group goes into the overflow menu, so does every group after it, though a smaller one would fit.
    float       room        = a.row.width() - fixed;
    const auto  keep        = [&room](float w) {
        if (room < w) {
            room = -1.f;
            return false;
        }
        room -= w;
        return true;
    };
    const bool show_speed = keep(speed_group);
    const bool show_steps = keep(steps_group);
    const bool show_time  = keep(time_group);
    const bool show_range = keep(range_group);
    const bool show_snap  = keep(snap_group);
    const bool show_zoom  = !m_collapsed && keep(zoom_group);
    m_overflowed = {!show_speed, !show_steps, !show_range, !show_snap, !m_collapsed && !show_zoom};
    const bool overflow   = !(show_speed && show_steps && show_time && show_range && show_snap && (show_zoom || m_collapsed));

    float right = a.row.right;
    const auto from_right = [&](float w) {
        right -= w;
        CanvasUi::place(CanvasUi::Point(right, top));
    };
    from_right(side);
    if (icon("##collapse", m_collapsed ? CanvasUi::Icon::ChevronUp : CanvasUi::Icon::ChevronDown,
             m_collapsed ? _u8L("Show the ribbon") : _u8L("Hide the ribbon"), "")) {
        m_collapsed        = !m_collapsed;
        m_settings_changed = true;
    }
    if (overflow) {
        from_right(side + gap);
        if (icon("##overflow", CanvasUi::Icon::Ellipsis, _u8L("More"), "", m_overflow_open))
            m_overflow_requested = true;
        m_overflow_anchor = CanvasUi::Point(right, a.row.top);
    }
    if (show_zoom) {
        from_right(side + gap);
        // TRN A button of the preview timeline: zooms the ribbon so that the layer of the playhead fills it.
        if (icon("##fit_layer", CanvasUi::Icon::MoveHorizontal, _u8L("Fit the layer"), ""))
            fit_layer();
        from_right(side + gap);
        if (icon("##zoom_in", CanvasUi::Icon::Plus, _u8L("Zoom in"), "")) {
            zoom_by(ZOOM_STEP);
        }
        right -= m.slider_width + gap;
        CanvasUi::place(CanvasUi::Point(right, std::round(a.row.top + 0.5f * (a.row.height() - CanvasUi::slider_height(m)))));
        float fraction = zoom_fraction();
        CanvasUi::SliderOptions zoom;
        zoom.tooltip = _u8L("Zoom of the ribbon");
        if (CanvasUi::slider("##zoom", fraction, 0.f, 1.f, zoom))
            set_zoom_fraction(fraction);
        from_right(side + gap);
        if (icon("##zoom_out", CanvasUi::Icon::Minus, _u8L("Zoom out"), "")) {
            zoom_by(1.0 / ZOOM_STEP);
        }
    }
    if (show_snap) {
        from_right(side + gap);
        // TRN A toggle of the preview timeline: the playhead and the range start stick to the ends of layers.
        if (icon("##snap", CanvasUi::Icon::Magnet, _u8L("Snap to layers"), "", m_snap))
            toggle_snap();
    }
    if (show_range) {
        right -= range_width + gap;
        text_slot(right, range_text, range_width, t.foreground);
        from_right(side + text_gap);
        if (icon("##single_layer", CanvasUi::Icon::Layers, _u8L("Single layer"), key(Shortcut::ToggleOneLayerMode), m_cursor.single_layer()))
            toggle_single_layer();
    }

    const CanvasUi::Painter::Clip left_clip(paint, CanvasUi::Rect(a.row.left, a.row.top, std::max(a.row.left, right - gap), a.row.bottom));
    float x = a.row.left;
    const auto at = [&](float w) {
        CanvasUi::place(CanvasUi::Point(std::round(x), top));
        x += w;
    };
    at(side + gap);
    // TRN A button of the preview timeline: moves the playhead to the last move of the layer below.
    if (icon("##layer_back", CanvasUi::Icon::SkipBack, _u8L("Previous layer"), key(Shortcut::LayerSliderDown)))
        step_layers(-1);
    if (show_steps) {
        at(side + gap);
        // TRN A button of the preview timeline: moves the playhead one move back.
        if (icon("##move_back", CanvasUi::Icon::ChevronLeft, _u8L("Previous move"), key(Shortcut::MovesSliderLeft)))
            step_moves(-1);
    }
    at(side + gap);
    if (icon("##play", m_playback.playing() ? CanvasUi::Icon::Stop : CanvasUi::Icon::Play,
             m_playback.playing() ? _u8L("Stop") : _u8L("Play"), key(Shortcut::TimelinePlay)))
        toggle_playback();
    if (show_steps) {
        at(side + gap);
        // TRN A button of the preview timeline: moves the playhead one move forward.
        if (icon("##move_forward", CanvasUi::Icon::ChevronRight, _u8L("Next move"), key(Shortcut::MovesSliderRight)))
            step_moves(1);
    }
    at(side + gap);
    if (icon("##layer_forward", CanvasUi::Icon::SkipForward, _u8L("Next layer"), key(Shortcut::LayerSliderUp)))
        step_layers(1);
    if (show_speed) {
        const float speed_top = std::round(a.row.top + 0.5f * (a.row.height() - CanvasUi::button_height(m, CanvasUi::ButtonSize::Sm)));
        CanvasUi::place(CanvasUi::Point(std::round(x), speed_top));
        const CanvasUi::Rect anchor(x, speed_top, x + speed_width, speed_top + CanvasUi::button_height(m, CanvasUi::ButtonSize::Sm));
        CanvasUi::ButtonOptions options;
        options.size      = CanvasUi::ButtonSize::Sm;
        options.has_popup = true;
        options.width     = speed_width;
        options.pressed   = CanvasUi::popup_open("##timeline_speed");
        options.tooltip   = _u8L("Playback speed");
        if (CanvasUi::button("##speed", speed_label(m_playback.speed()), options))
            CanvasUi::open_popup("##timeline_speed");
        draw_speed_menu(anchor);
        x += speed_group;
    } else
        x += section;

    if (show_time) {
        text_slot(x, time_text, time_width, t.foreground);
        x += time_group;
    }

    const CanvasUi::Rect layer_rect(x, a.row.top, x + layer_width, a.row.bottom);
    const CanvasUi::ZoneState layer_zone = CanvasUi::zone("##layer_value", layer_rect, CanvasUi::Cursor::Pointer);
    if (layer_zone.held || layer_zone.hovered) {
        const float pad = m.px(CanvasUi::space<4>());
        const float top = std::round(0.5f * (a.row.top + a.row.bottom - side));
        paint.fill_rect(CanvasUi::Rect(std::round(x) - pad, top, std::round(x) + layer_width + pad, top + side), layer_zone.held ? t.selection : t.accent,
                        m.icon_button_radius);
    }
    text_slot(x, layer_text, layer_width, t.foreground);
    if (layer_zone.released)
        open_go_to_layer();
    if (layer_zone.hovered)
        CanvasUi::tooltip_for("##layer_value_tip", _u8L("Jump to layer"), key(Shortcut::GoToLayer));
    x += layer_width + text_gap;
    text_slot(x, z_text, z_width, t.muted_foreground);
    x += z_width + text_gap;

    const auto here = m_marks.at(layer);
    const auto has  = [&](Type type) { return here != m_marks.all().end() && here->type == type; };
    CanvasUi::Availability edit;
    if (!m_marks.editable())
        edit = CanvasUi::Availability{false, m_marks.sequential() ? _u8L("Marks cannot be changed in a print by object.") :
                                                            _u8L("Marks cannot be changed in a G-code file.")};
    // A layer holds one mark, so the buttons of the other kinds wait until it is deleted.
    const auto free_for = [&](bool own) {
        if (!edit.enabled || own || here == m_marks.all().end())
            return edit;
        return CanvasUi::Availability{false, _u8L("This layer already has a mark. Delete it to add another one.")};
    };
    const CanvasUi::Rect marks_anchor(std::round(x), a.row.top, std::round(x) + 3.f * (side + gap), a.row.top);
    at(side + gap);
    // TRN A button of the preview timeline: adds a pause before the layer of the playhead, or opens the one there.
    if (icon("##mark_pause", CanvasUi::Icon::Pause, _u8L("Pause before this layer"), "", has(PausePrint), free_for(has(PausePrint)))) {
        if (has(PausePrint))
            open_mark(layer, CanvasUi::Point(marks_anchor.left, top));
        else
            m_marks.add(layer, PausePrint);
    }
    const bool             filament_here = has(ToolChange) || has(ColorChange);
    CanvasUi::Availability filament      = free_for(filament_here);
    if (filament.enabled && !filament_here && (m_marks.extruder_colors().size() < 2 || !m_marks.can_change_color()))
        filament = CanvasUi::Availability{false, _u8L("The filament cannot be changed in this print.")};
    at(side + gap);
    // TRN A button of the preview timeline: changes the filament before the layer of the playhead.
    if (icon("##mark_filament", CanvasUi::Icon::Droplet, _u8L("Change filament before this layer"), "", filament_here || CanvasUi::popup_open("##timeline_filaments"), filament)) {
        if (filament_here)
            open_mark(layer, CanvasUi::Point(marks_anchor.left + side + gap, top));
        else {
            m_filament_layer = layer;
            m_filament_anchor = CanvasUi::Rect(marks_anchor.left + side + gap, top, marks_anchor.left + 2.f * side + gap, top + side);
            m_filaments_requested = true;
        }
    }
    at(side + gap);
    // TRN A button of the preview timeline: adds custom G-code before the layer of the playhead, or opens the one there.
    const bool gcode_here = has(Custom) || has(Template);
    if (icon("##mark_gcode", CanvasUi::Icon::Diamond, _u8L("Custom G-code before this layer"), "", gcode_here || (CanvasUi::popup_open("##timeline_mark") && m_mark_layer == layer), free_for(gcode_here))) {
        open_mark(layer, CanvasUi::Point(marks_anchor.left + 2.f * (side + gap), top));
    }
    x += section;
    text_slot(x, move_text, a.row.right - x, t.foreground);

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
    const auto   t_of  = [&](float x) { return std::clamp(double(x - c.left) / double(c.width()) * total, 0.0, total); };
    const size_t in    = m_cursor.in_layer();
    const size_t layer = playhead_layer();
    const double now   = playhead_time();

    if (m_profile_size.width != c.width() || m_profile_size.height != c.height()) {
        m_profile_size = CanvasUi::Size(c.width(), c.height());
        m_profile.clear();
        const int columns = int(std::ceil(c.width()));
        for (int i = 0; i < columns; ++i) {
            const double time  = t_of(c.left + float(i) + 0.5f);
            const size_t l     = m_model.layer_of(m_model.move_at_time(time));
            const float  h     = m_z_max > 0.f ? std::max(1.f, std::round(m_model.layer_z(l) / m_z_max * c.height())) : 1.f;
            m_profile.push_back({l, time, h});
        }
    }
    // The layers shown fill the profile; the rest keep only its edge, so the two differ by more than their colours. Columns
    // of one height and one state are drawn as one rectangle.
    {
        const CanvasUi::Painter::SharpFills sharp(paint);
        const float edge  = std::max(1.f, std::round(m.px(CanvasUi::Stroke::md)));
        size_t      start = 0;
        for (size_t i = 1; i <= m_profile.size(); ++i) {
            const ProfileColumn& first = m_profile[start];
            const bool on = first.layer >= in && first.time <= now;
            if (i < m_profile.size() && m_profile[i].height == first.height && (m_profile[i].layer >= in && m_profile[i].time <= now) == on)
                continue;
            const float top = c.bottom - first.height;
            paint.fill_rect(CanvasUi::Rect(c.left + float(start), top, std::min(c.right, c.left + float(i)), on ? c.bottom : top + edge),
                            on ? t.primary_strong : t.muted_foreground);
            start = i;
        }
    }
    paint.line(CanvasUi::Point(c.left, c.bottom), CanvasUi::Point(c.right, c.bottom), t.border, m.outline);

    const CanvasUi::Font font = ui().caption_font();
    for (const double tick : time_ruler_ticks(total, c.width(), m.px(CanvasUi::space<80>()))) {
        const float x = std::round(x_of(tick));
        paint.line(CanvasUi::Point(x, c.bottom), CanvasUi::Point(x, c.bottom + m.px(CanvasUi::space<4>())), t.muted_foreground, m.outline);
        paint.text(font, CanvasUi::Point(x + m.px(CanvasUi::space<2>()), c.bottom + m.px(CanvasUi::space<2>())), t.muted_foreground,
                   ruler_label(tick));
    }

    if (!m_collapsed && m_ribbon_width > 0.f) {
        const double offset = ribbon_offset();
        const float  left   = std::round(x_of(m_scale.time_at_x(offset)));
        const float  right  = std::round(x_of(m_scale.time_at_x(offset + double(m_ribbon_width))));
        paint.stroke_rect(CanvasUi::Rect(left, c.top, std::max(left + 2.f, right), c.bottom), t.muted_foreground, m.outline,
                          m.px(CanvasUi::Radius::sm));
    }

    const float bracket_x = std::round(x_of(m_model.layer_start(in)));
    const float stroke    = m.px(CanvasUi::Stroke::md);
    const float arm       = m.px(CanvasUi::space<4>());
    paint.line(CanvasUi::Point(bracket_x, c.top), CanvasUi::Point(bracket_x, c.bottom), t.primary_strong, stroke);
    paint.line(CanvasUi::Point(bracket_x, c.top), CanvasUi::Point(bracket_x + arm, c.top), t.primary_strong, stroke);
    paint.line(CanvasUi::Point(bracket_x, c.bottom), CanvasUi::Point(bracket_x + arm, c.bottom), t.primary_strong, stroke);

    const float play_x = std::round(x_of(now));
    paint.line(CanvasUi::Point(play_x, c.top), CanvasUi::Point(play_x, c.bottom), t.primary_strong, m.px(CanvasUi::space<2>()));
    paint.fill_rect(CanvasUi::Rect(play_x - arm, c.top, play_x + arm, c.top + arm), t.primary_strong, m.px(CanvasUi::Radius::sm));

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
        const CanvasUi::Rect area(x - 0.5f * target, a.overview.top, x + 0.5f * target, c.top);
        CanvasUi::ScopedId     scope(int(group.first));
        const CanvasUi::ZoneState z = CanvasUi::zone("##mark", area, group.count == 1 ? CanvasUi::Cursor::Pointer : CanvasUi::Cursor::Default);
        if (group.count == 1) {
            const auto it = ticks[group.first];
            if (z.held || z.hovered)
                paint.fill_rect(CanvasUi::Rect(x - 0.5f * badge, marks_y - 0.5f * badge, x + 0.5f * badge, marks_y + 0.5f * badge),
                                z.held ? t.selection : t.accent, m.px(CanvasUi::Radius::sm));
            paint.line(CanvasUi::Point(x, marks_y), CanvasUi::Point(x, c.top), CanvasUi::faded(m_marks.color(it), 0.7f), m.outline);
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

    const CanvasUi::Rect      bracket_area(bracket_x - 0.5f * target, c.top, bracket_x + 0.5f * target, c.bottom);
    const CanvasUi::ZoneState bracket = CanvasUi::zone("##bracket", bracket_area, CanvasUi::Cursor::ResizeHorizontal);
    if (bracket.hovered && m_drag == Drag::None)
        CanvasUi::tooltip_for("##bracket_tip", _u8L("Start of the shown layers"), key(Shortcut::TimelineSetStart));
    if (bracket.pressed)
        m_drag = Drag::Bracket;

    const CanvasUi::Rect      area(c.left, c.top, c.right, a.overview.bottom);
    const CanvasUi::ZoneState z     = CanvasUi::zone("##overview", area, CanvasUi::Cursor::ResizeHorizontal);
    const CanvasUi::Pointer   mouse = CanvasUi::pointer();
    if (z.pressed && m_drag == Drag::None)
        m_drag = Drag::Overview;
    if (m_drag == Drag::Overview && mouse.held) {
        m_playback.stop();
        const size_t move = m_model.move_at_time(t_of(mouse.pos.x));
        set_playhead(m_snap ? m_model.layer_last_move(m_model.layer_of(move)) : move);
    }
    if (m_drag == Drag::Bracket && mouse.held) {
        const size_t move   = m_model.move_at_time(t_of(mouse.pos.x));
        size_t       target = m_model.layer_of(move);
        if (!m_snap && target + 1 < m_model.layers_count() && t_of(mouse.pos.x) > 0.5 * (m_model.layer_start(target) + m_model.layer_end(target)))
            ++target;
        change_cursor([&] { m_cursor.set_in_layer(m_model, target); });
    }
    if (z.hovered && m_drag == Drag::None && !bracket.hovered) {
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
    const float              inset  = m.px(CanvasUi::space<2>());
    const float              number = m.px(CanvasUi::space<6>());

    const CanvasUi::Painter::Clip clip(paint, r);
    const size_t first = m_model.layer_of(m_scale.move_at_x(offset));
    const size_t last  = m_model.layer_of(m_scale.move_at_x(offset + double(r.width())));
    float        last_label_right = -1e9f;
    for (size_t l = first; l <= last && l < m_model.layers_count(); ++l) {
        const float left  = std::round(r.left + float(m_scale.layer_x(l) - offset));
        const float right = std::round(r.left + float(m_scale.layer_x(l) + m_scale.layer_width(l) - offset));
        const CanvasUi::Rect clip_rect(left + inset, r.top, right - inset, r.bottom);
        const bool before = l < in;
        const bool after  = l > layer;
        const bool current = l == layer;
        if (!before)
            paint.fill_rect(clip_rect, after ? CanvasUi::faded(t.secondary, 0.5f) : t.secondary, radius);
        paint.stroke_rect(clip_rect, current ? t.primary_strong : t.border, current ? m.px(CanvasUi::Stroke::md) : m.outline, radius);

        const float strip_top = r.bottom - inset - strip - m.px(CanvasUi::space<2>());
        const size_t first_move = m_model.layer_first_move(l);
        for (const TimelineRoleSpan& span : m_model.role_spans(l)) {
            if (span.role >= m_role_colors.size())
                continue;
            const float sl = r.left + float(m_scale.move_x(span.first_move) - offset);
            const float sr = r.left + float(m_scale.move_x(span.end_move - 1) + m_scale.move_width(span.end_move - 1) - offset);
            CanvasUi::Color color = m_role_colors[span.role];
            if (after || before || m_model.move_start(span.first_move) >= now)
                color = CanvasUi::faded(color, 0.35f);
            paint.fill_rect(CanvasUi::Rect(std::max(sl, clip_rect.left + inset), strip_top, std::min(sr, clip_rect.right - inset), strip_top + strip), color);
        }
        if (m_scale.layer_shows_moves(l) && m_scale.move_width(first_move) >= m.px(CanvasUi::space<4>())) {
            const float tick_top = strip_top - m.px(CanvasUi::space<4>());
            for (size_t mv = first_move; mv <= m_model.layer_last_move(l); ++mv) {
                const float x = std::round(r.left + float(m_scale.move_x(mv) - offset));
                if (x < r.left || x > r.right)
                    continue;
                paint.line(CanvasUi::Point(x, tick_top), CanvasUi::Point(x, strip_top), t.muted_foreground, m.outline);
            }
        }
        const std::string label = std::to_string(l + 1);
        const float       lw    = font.width(label);
        if (current || (left + number > last_label_right && lw + 2.f * number < right - left)) {
            paint.text(font, CanvasUi::Point(left + number, r.top + inset + m.px(CanvasUi::space<2>())), current ? t.primary_strong : t.foreground,
                       label);
            last_label_right = left + number + lw + number;
        }
        const auto mark = m_marks.at(l);
        if (mark != m_marks.all().end())
            draw_mark_glyph(CanvasUi::Point(left + inset, r.top + 0.5f * r.height()), mark->type, m_marks.color(mark), m.px(CanvasUi::space<4>()));
    }

    const float center = std::round(r.left + 0.5f * r.width());
    paint.line(CanvasUi::Point(center, r.top), CanvasUi::Point(center, r.bottom), t.primary_strong, m.px(CanvasUi::space<2>()));
    // TRN The label of the playhead on the preview timeline: its layer and height, as "96 · 19.20".
    const std::string label = format(_u8L("%1% · %2%"), layer + 1, layer_z_text(layer_z(layer)));
    const float       lw    = std::round(font.width(label) + m.px(CanvasUi::space<12>()));
    const float       lh    = std::round(font.size() + m.px(CanvasUi::space<4>()));
    const CanvasUi::Rect pill(std::round(center - 0.5f * lw), r.top, std::round(center - 0.5f * lw) + lw, r.top + lh);
    paint.fill_rect(pill, t.tooltip, radius);
    paint.text(font, CanvasUi::Point(pill.left + m.px(CanvasUi::space<6>()), pill.top + m.px(CanvasUi::space<2>())), t.tooltip_foreground, label);

    const CanvasUi::ZoneState z     = CanvasUi::zone("##ribbon", r, CanvasUi::Cursor::ResizeHorizontal);
    const CanvasUi::Pointer   mouse = CanvasUi::pointer();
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
    if (mouse.context_pressed && r.contains(mouse.pos) && m_marks.editable()) {
        m_menu_layer  = m_model.layer_of(m_scale.move_at_x(offset + double(mouse.pos.x - r.left)));
        m_menu_anchor = mouse.pos;
        m_menu_requested   = true;
    }
}

void PreviewTimeline::draw_mark_glyph(const CanvasUi::Point& c, Type type, const CanvasUi::Color& color, float radius) const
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
    if (CanvasUi::contrast_ratio(color, theme().card) < 1.5f)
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

void PreviewTimeline::draw_go_to_layer()
{
    const CanvasUi::Metrics& m = metrics();
    if (m_go_to_layer_requested) {
        m_go_to_layer = static_cast<long long>(playhead_layer() + 1);
        CanvasUi::open_popup("##timeline_go_to");
        m_go_to_layer_requested = false;
    }
    if (!CanvasUi::popup_open("##timeline_go_to"))
        return;
    const std::string prompt = _u8L("Please enter the layer number.") + " (1 - " + std::to_string(m_model.layers_count()) + "):";
    const CanvasUi::FontMeasure measure;
    const float width  = std::max(m.px(CanvasUi::space<240>()), measure.width(prompt));
    const float line   = ui().regular_font().size() + m.item_gap;
    CanvasUi::PopoverOptions options;
    options.title   = _u8L("Jump to layer");
    options.content = CanvasUi::Size(width, line + m.field_height + m.item_gap + CanvasUi::button_height(m));
    CanvasUi::Positioner anchor = CanvasUi::Positioner::point(m_areas.row.left + 0.3f * m_areas.row.width(), m_areas.row.top);
    anchor.y.forward       = false;
    anchor.y.backward_from = m_areas.row.top - m.popup_side_offset;
    CanvasUi::Popover popover("##timeline_go_to", anchor, options);
    if (!popover.open())
        return;
    const CanvasUi::Rect c = popover.content();
    CanvasUi::Painter::current().text(ui().regular_font(), CanvasUi::Point(c.left, c.top), theme().foreground, prompt);
    CanvasUi::place(CanvasUi::Point(c.left, c.top + line));
    CanvasUi::NumberFieldOptions field;
    field.width     = width;
    const bool enter = CanvasUi::number_field("##go_to_layer", m_go_to_layer, field);
    const float ok_w = CanvasUi::button_width(m, measure, _u8L("OK"));
    CanvasUi::place(CanvasUi::Point(c.right - ok_w, c.top + line + m.field_height + m.item_gap));
    CanvasUi::ButtonOptions ok;
    ok.variant = CanvasUi::ButtonVariant::Default;
    if (CanvasUi::button("##go_to_ok", _u8L("OK"), ok) || enter) {
        if (m_go_to_layer >= 1 && size_t(m_go_to_layer) <= m_model.layers_count())
            jump_to_layer(size_t(m_go_to_layer - 1));
        popover.close();
    }
}

void PreviewTimeline::draw_layer_menu()
{
    if (m_menu_requested) {
        CanvasUi::open_popup("##timeline_layer_menu");
        m_menu_requested = false;
    }
    const size_t layer = m_menu_layer;
    const auto   it    = m_marks.at(layer);
    enum : int { AddPause, AddCustom, AddTemplate, JumpTo, EditCustom, DeleteMark, FilamentBase = 100 };
    const std::optional<int> picked =
        CanvasUi::menu_popup("##timeline_layer_menu", CanvasUi::Positioner::point(m_menu_anchor.x, m_menu_anchor.y), [&]() {
            std::vector<CanvasUi::MenuItem> items;
            if (it == m_marks.all().end()) {
                items.push_back(CanvasUi::MenuItem::item(AddPause, _u8L("Add Pause")));
                items.push_back(CanvasUi::MenuItem::item(AddCustom, _u8L("Add Custom G-code")));
                if (m_marks.template_available())
                    items.push_back(CanvasUi::MenuItem::item(AddTemplate, _u8L("Add Custom Template")));
                items.push_back(CanvasUi::MenuItem::item(JumpTo, _u8L("Jump to layer")));
            } else if (it->type == PausePrint)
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
        });
    if (!picked)
        return;
    switch (*picked) {
    case AddPause: m_marks.add(layer, PausePrint); break;
    case AddTemplate: m_marks.add(layer, Template); break;
    case AddCustom:
    case EditCustom:
        jump_to_layer(layer);
        open_mark(layer, m_menu_anchor);
        break;
    case JumpTo: open_go_to_layer(); break;
    case DeleteMark: m_marks.erase(layer); break;
    default:
        if (*picked > FilamentBase)
            m_marks.add(layer, ToolChange, *picked - FilamentBase);
        break;
    }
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
    enum : int { MovesBack, MovesForward, SingleLayer, Snap, ZoomIn, ZoomOut, FitLayer, SpeedBase = 100 };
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
            if (m_overflowed.range || m_overflowed.snap)
                separate();
            if (m_overflowed.range)
                items.push_back(CanvasUi::MenuItem::checkbox_item(SingleLayer, _u8L("Single layer"), m_cursor.single_layer()));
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
    case SingleLayer: toggle_single_layer(); break;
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
