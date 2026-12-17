#include "PreviewTimeline.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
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
#include "CanvasUi/Layout.hpp"
#include "CanvasUi/Measure.hpp"
#include "CanvasUi/Menu.hpp"
#include "CanvasUi/MenuPopup.hpp"
#include "CanvasUi/Metrics.hpp"
#include "CanvasUi/NumberField.hpp"
#include "CanvasUi/Paint.hpp"
#include "CanvasUi/Popover.hpp"
#include "CanvasUi/Select.hpp"
#include "CanvasUi/TextArea.hpp"
#include "CanvasUi/TextField.hpp"
#include "CanvasUi/Theme.hpp"
#include "CanvasUi/Types.hpp"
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

using namespace CustomGCode;
using namespace timeline_parts;

void PreviewTimeline::draw_speed_menu(const CanvasUi::Rect& anchor)
{
    const std::optional<int> picked = CanvasUi::menu_popup("##timeline_speed", CanvasUi::Positioner::above(anchor, metrics().popup_side_offset),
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

void PreviewTimeline::draw_add_mark_menu()
{
    if (m_requested.add_mark) {
        CanvasUi::open_popup("##timeline_add_mark");
        m_requested.add_mark = false;
    }
    const size_t layer = playhead_layer();
    CanvasUi::Positioner anchor = CanvasUi::Positioner::above(m_add_mark_anchor, metrics().popup_side_offset);
    const std::optional<int> picked = CanvasUi::menu_popup("##timeline_add_mark", anchor, [&]() { return layer_menu_items(layer, true); });
    m_add_mark_open = CanvasUi::popup_open("##timeline_add_mark");
    if (picked)
        apply_layer_menu(*picked, layer, CanvasUi::Point(m_add_mark_anchor.left, m_add_mark_anchor.top));
}

void PreviewTimeline::draw_range_popover()
{
    const CanvasUi::Metrics& m = metrics();
    const CanvasUi::Theme&   t = theme();
    if (m_requested.range) {
        CanvasUi::open_popup("##timeline_range");
        m_requested.range = false;
    }
    m_range_open = CanvasUi::popup_open("##timeline_range");
    if (!m_range_open)
        return;
    const CanvasUi::Font        regular = ui().regular_font();
    const CanvasUi::Font        caption = ui().caption_font();
    const CanvasUi::FontMeasure measure(regular);
    // TRN Over the field of the first layer of the range shown, in the popover of the preview timeline.
    const std::string from_label = _u8L_CONTEXT("First layer", "Timeline range");
    // TRN Over the field of the last layer of the range shown, in the popover of the preview timeline.
    const std::string to_label = _u8L_CONTEXT("Last layer", "Timeline range");
    // TRN Under the fields of the range of layers on the preview timeline: what they take.
    const std::string hint = _u8L("A layer number, or a height as 7.8mm");
    // TRN A switch of the popover of the range of layers on the preview timeline.
    const std::string single_label = _u8L("One layer only");
    // TRN A button of the popover of the range of layers on the preview timeline: shows every layer.
    const std::string whole_label = _u8L("Whole print");
    const std::string apply_label = _u8L("Apply");
    const float gap      = m_sizes.footer_gap;
    const float width    = std::max({m_sizes.range_width, measure.width(from_label) + measure.width(to_label) + 2.f * gap, caption.width(hint)});
    const float field_w  = std::floor(0.5f * (width - gap));
    const float label_h  = std::round(regular.size() + m.item_gap);
    const float switch_h = CanvasUi::field_switch_height(m, measure, single_label, width);
    const float buttons  = CanvasUi::button_height(m);
    CanvasUi::PopoverOptions options;
    // TRN The title of the popover of the range of layers shown in the preview.
    options.title   = _u8L("Shown layers");
    options.content = CanvasUi::Size(width, label_h + m.control_height + m.item_gap + std::round(caption.size()) + m.item_gap + switch_h + m.item_gap + buttons);
    CanvasUi::Popover popover("##timeline_range", CanvasUi::Positioner::above(m_range_anchor, m.popup_side_offset, true), options);
    if (!popover.open())
        return;
    const CanvasUi::Rect    c      = popover.content();
    const CanvasUi::Painter paint  = CanvasUi::Painter::current();
    const float             second = c.left + field_w + gap;
    paint.text(regular, CanvasUi::Point(c.left, c.top), t.foreground, from_label);
    paint.text(regular, CanvasUi::Point(second, c.top), t.foreground, to_label);
    CanvasUi::place(CanvasUi::Point(c.left, c.top + label_h));
    CanvasUi::TextFieldOptions field;
    field.width = field_w;
    field.focus = !m_range_single;
    // TRN Why the field of the first layer is unavailable in the popover of the range on the preview timeline.
    field.availability = m_range_single ? CanvasUi::Availability{false, _u8L("Only the last layer is shown.")} : CanvasUi::Availability{};
    bool enter  = CanvasUi::text_field("##range_from", m_range_from, field);
    field.availability = {};
    CanvasUi::place(CanvasUi::Point(second, c.top + label_h));
    field.focus = m_range_single;
    enter       = CanvasUi::text_field("##range_to", m_range_to, field) || enter;

    const std::optional<size_t> from = parse_layer_entry(m_range_from, m_model);
    const std::optional<size_t> to   = parse_layer_entry(m_range_to, m_model);
    const bool                  valid = to && (m_range_single || from);
    float y = c.top + label_h + m.control_height + m.item_gap;
    paint.text(caption, CanvasUi::Point(c.left, y), valid ? t.muted_foreground : t.warning, hint);
    y += std::round(caption.size()) + m.item_gap;
    CanvasUi::place(CanvasUi::Point(c.left, y));
    CanvasUi::FieldOptions single_field;
    single_field.label = single_label;
    single_field.width = width;
    CanvasUi::field_switch("##range_single", m_range_single, single_field);
    y += switch_h + m.item_gap;

    const std::vector<float> footer = CanvasUi::footer_lefts(c.right, {CanvasUi::button_width(m, measure, whole_label),
                                                                       CanvasUi::button_width(m, measure, apply_label)}, gap);
    CanvasUi::place(CanvasUi::Point(footer[0], y));
    if (CanvasUi::button("##range_whole", whole_label)) {
        show_whole_print();
        popover.close();
    }
    CanvasUi::place(CanvasUi::Point(footer[1], y));
    CanvasUi::ButtonOptions apply;
    apply.variant = CanvasUi::ButtonVariant::Default;
    if (!valid)
        apply.availability = CanvasUi::Availability{false, hint};
    if ((CanvasUi::button("##range_apply", apply_label, apply) || enter) && valid) {
        apply_range(m_range_single ? *to : *from, *to, m_range_single);
        popover.close();
    }
}

void PreviewTimeline::draw_jump_popover()
{
    const CanvasUi::Metrics& m = metrics();
    if (m_requested.jump) {
        m_jump_text = std::to_string(m_jump_to_move ? playhead_move_in_layer() : playhead_layer() + 1);
        CanvasUi::open_popup("##timeline_jump");
        m_requested.jump = false;
    }
    m_jump_open = CanvasUi::popup_open("##timeline_jump");
    if (!m_jump_open)
        return;
    const size_t      count  = m_jump_to_move ? moves_in_playhead_layer() : m_model.layers_count();
    const std::string prompt = m_jump_to_move ?
                                   // TRN The prompt of the popover of the preview timeline that moves the playhead to a move of its layer: the
                                   // number of moves of the layer.
                                   format(_u8L("Please enter the move number (1–%1%):"), count) :
                                   // TRN The prompt of the popover of the preview timeline that moves the playhead to a layer: the number of
                                   // layers.
                                   format(_u8L("Please enter the layer number (1–%1%):"), count);
    const CanvasUi::FontMeasure measure;
    const float width = std::max(m_sizes.jump_width, measure.width(prompt));
    const float line  = std::round(ui().regular_font().size() + m.item_gap);
    CanvasUi::PopoverOptions options;
    options.title   = m_jump_to_move ? _u8L("Jump to move") : _u8L("Jump to layer");
    options.content = CanvasUi::Size(width, line + m.control_height + m.item_gap + CanvasUi::button_height(m));
    // Over the value it was opened from; from the keyboard, over the layer value.
    const float x = m_jump_anchor_x - m_sizes.jump_offset;
    CanvasUi::Popover popover("##timeline_jump", CanvasUi::Positioner::above(CanvasUi::Rect(x, m_areas.row.top, x, m_areas.row.top), m.popup_side_offset), options);
    if (!popover.open())
        return;
    const CanvasUi::Rect c = popover.content();
    CanvasUi::Painter::current().text(ui().regular_font(), CanvasUi::Point(c.left, c.top), theme().foreground, prompt);
    CanvasUi::place(CanvasUi::Point(c.left, c.top + line));
    CanvasUi::TextFieldOptions field;
    field.width      = width;
    field.focus      = true;
    const bool enter = CanvasUi::text_field("##jump_value", m_jump_text, field);
    const float ok_w = CanvasUi::button_width(m, measure, _u8L("OK"));
    CanvasUi::place(CanvasUi::Point(c.right - ok_w, c.top + line + m.control_height + m.item_gap));
    CanvasUi::ButtonOptions ok;
    ok.variant = CanvasUi::ButtonVariant::Default;
    if (CanvasUi::button("##jump_ok", _u8L("OK"), ok) || enter) {
        const std::optional<long long> number = CanvasUi::parse_integer(m_jump_text);
        if (number && *number >= 1 && size_t(*number) <= count) {
            if (m_jump_to_move)
                jump_to_move_in_layer(size_t(*number - 1));
            else
                jump_to_layer(size_t(*number - 1));
        }
        popover.close();
    }
}

void PreviewTimeline::open_mark(size_t layer, const CanvasUi::Point& at)
{
    const auto mark = m_marks.at(layer);
    m_mark_layer    = layer;
    m_mark_anchor   = at;
    m_mark_draft    = m_marks.has(mark) && mark->type == Custom ? mark->extra : std::string();
    m_requested.mark     = true;
}

void PreviewTimeline::draw_marks_list()
{
    if (m_requested.marks_list) {
        CanvasUi::open_popup("##timeline_marks");
        m_requested.marks_list = false;
    }
    m_list_open = CanvasUi::popup_open("##timeline_marks");
    if (!m_list_open)
        return;
    const std::vector<size_t> layers = m_list_layers;
    const std::optional<int>  picked = CanvasUi::show_menu_popup("##timeline_marks", CanvasUi::Positioner::below(m_list_anchor, metrics().popup_side_offset), [&]() {
        std::vector<CanvasUi::MenuItem> items;
        for (const size_t l : layers) {
            const auto it = m_marks.at(l);
            if (!m_marks.has(it))
                continue;
            CanvasUi::MenuItem item = CanvasUi::MenuItem::item(int(l), mark_type_name(it->type));
            // TRN A row of the list of marks on the preview timeline: the layer and height of the mark.
            item.value = layer_text(l, layer_z(l)) + " · " + legend_time(float(m_model.layer_start(l)), translated_legend_units());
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
    if (m_requested.mark) {
        CanvasUi::open_popup("##timeline_mark");
        m_requested.mark = false;
    }
    m_mark_open = CanvasUi::popup_open("##timeline_mark");
    if (!m_mark_open)
        return;
    const auto  it      = m_marks.at(m_mark_layer);
    const bool  creating = !m_marks.has(it);
    const Type  type    = creating ? Custom : it->type;
    const bool  code    = type == Custom;
    const float width   = m_sizes.mark_width;
    const float line    = std::round(ui().regular_font().size() + m.item_gap);
    const float area_h  = m_sizes.mark_code_height;
    const float buttons = CanvasUi::button_height(m);
    float       height  = 2.f * line + m.item_gap + buttons;
    if (code)
        height += area_h + m.item_gap;
    if (type == ToolChange && m_marks.extruder_colors().size() > 1)
        height += m.control_height + m.item_gap;

    CanvasUi::PopoverOptions options;
    options.title   = mark_type_name(type);
    options.content = CanvasUi::Size(width, height);
    const CanvasUi::Rect at(m_mark_anchor.x, m_mark_anchor.y, m_mark_anchor.x, m_mark_anchor.y);
    CanvasUi::Popover    popover("##timeline_mark", CanvasUi::Positioner::above(at, m.popup_side_offset), options);
    if (!popover.open())
        return;
    const CanvasUi::Rect    c     = popover.content();
    const CanvasUi::Painter paint = CanvasUi::Painter::current();
    float                   y     = c.top;
    // TRN Where a mark of the preview timeline stands: its layer and its height.
    paint.text(ui().regular_font(), CanvasUi::Point(c.left, y), t.muted_foreground,
               layer_text(m_mark_layer, layer_z(m_mark_layer)));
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
    const std::vector<float> footer = CanvasUi::footer_lefts(c.right, {CanvasUi::button_width(m, measure, _u8L("Delete")),
                                                                       CanvasUi::button_width(m, measure, _u8L("Done"))}, m_sizes.footer_gap);
    if (editable && !creating) {
        CanvasUi::place(CanvasUi::Point(footer[0], y));
        CanvasUi::ButtonOptions remove;
        remove.variant = CanvasUi::ButtonVariant::Ghost;
        if (CanvasUi::button("##mark_delete", _u8L("Delete"), remove)) {
            m_marks.erase(m_mark_layer);
            popover.close();
        }
    }
    CanvasUi::place(CanvasUi::Point(footer[1], y));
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
    if (!m_marks.has(it)) {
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
    if (m_marks.extruder_colors().size() > 1 && (!m_marks.has(it) || it->type == ToolChange)) {
        items.push_back(CanvasUi::MenuItem::group_label(_u8L("Change Filament")));
        for (size_t i = 0; i < m_marks.extruder_colors().size(); ++i) {
            CanvasUi::MenuItem item = CanvasUi::MenuItem::item(FilamentBase + int(i + 1), format(_u8L("Filament %1%"), i + 1));
            if (!m_marks.can_change_color())
                item.availability = CanvasUi::Availability{false, _u8L("The filament cannot be changed in this print.")};
            items.push_back(std::move(item));
        }
        if (m_marks.has(it))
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
        if (layer != playhead_layer())
            jump_to_layer(layer);
        open_mark(layer, anchor);
        break;
    case JumpTo: open_jump_to_layer(); break;
    case DeleteMark: m_marks.erase(layer); break;
    default:
        if (picked > FilamentBase)
            m_marks.add(layer, ToolChange, picked - FilamentBase);
        break;
    }
}

void PreviewTimeline::draw_layer_menu()
{
    if (m_requested.layer_menu) {
        CanvasUi::open_popup("##timeline_layer_menu");
        m_requested.layer_menu = false;
    }
    const size_t             layer  = m_menu_layer;
    const std::optional<int> picked = CanvasUi::menu_popup("##timeline_layer_menu", CanvasUi::Positioner::point(m_menu_anchor.x, m_menu_anchor.y),
                                                           [&]() { return layer_menu_items(layer, false); });
    if (picked)
        apply_layer_menu(*picked, layer, m_menu_anchor);
}

void PreviewTimeline::draw_overflow_menu()
{
    if (m_requested.overflow) {
        CanvasUi::open_popup("##timeline_overflow");
        m_requested.overflow = false;
    }
    m_overflow_open = CanvasUi::popup_open("##timeline_overflow");
    enum : int { MovesBack, MovesForward, Snap, ZoomIn, ZoomOut, FitLayer, SpeedBase = 100 };
    const std::optional<int> picked =
        CanvasUi::menu_popup("##timeline_overflow",
                             CanvasUi::Positioner::above(CanvasUi::Rect(m_overflow_anchor.x, m_areas.row.top, m_overflow_anchor.x + metrics().icon_button, m_areas.row.bottom),
                                                         metrics().popup_side_offset, true), [this]() {
            std::vector<CanvasUi::MenuItem> items;
            const auto separate = [&items]() {
                if (!items.empty())
                    items.push_back(CanvasUi::MenuItem::separator());
            };
            if (m_overflowed.steps) {
                items.push_back(CanvasUi::MenuItem::item(MovesBack, _u8L("Previous move"), key(Shortcut::MovesSliderLeft)));
                items.push_back(CanvasUi::MenuItem::item(MovesForward, _u8L("Next move"), key(Shortcut::MovesSliderRight)));
            }
            if (m_overflowed.snap) {
                separate();
                items.push_back(CanvasUi::MenuItem::checkbox_item(Snap, _u8L("Snap to layers"), m_snap));
            }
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
