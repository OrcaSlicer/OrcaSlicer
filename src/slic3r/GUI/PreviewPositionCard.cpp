#include "PreviewPositionCard.hpp"

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "CanvasUi/Button.hpp"
#include "CanvasUi/Card.hpp"
#include "CanvasUi/Context.hpp"
#include "CanvasUi/Font.hpp"
#include "CanvasUi/FontMeasure.hpp"
#include "CanvasUi/Icons.hpp"
#include "CanvasUi/Layout.hpp"
#include "CanvasUi/Measure.hpp"
#include "CanvasUi/Menu.hpp"
#include "CanvasUi/MenuPopup.hpp"
#include "CanvasUi/Metrics.hpp"
#include "CanvasUi/Paint.hpp"
#include "CanvasUi/Popover.hpp"
#include "CanvasUi/Theme.hpp"
#include "CanvasUi/Tokens.hpp"
#include "CanvasUi/Types.hpp"
#include "I18N.hpp"
#include "MovePanelLayout.hpp"
#include "PreviewOverlayLayout.hpp"
#include "format.hpp"

namespace Slic3r {
namespace GUI {

namespace {

struct GroupSize
{
    float label{0.f};
    float value{0.f};
    float width{0.f};
};

GroupSize group_size(const PositionCardGroup& group, const CanvasUi::Font& regular, const CanvasUi::Font& bold, float label_gap)
{
    GroupSize size;
    for (const PositionCardRow& row : group.rows) {
        size.label = std::max(size.label, regular.width(row.label));
        size.value = std::max({size.value, regular.width(row.value.text), regular.width(row.value.widest)});
    }
    size.width = std::ceil(std::max(bold.width(group.title), size.label + label_gap + size.value));
    return size;
}

float slot_width(const CanvasUi::Font& font, const PositionCardValue& value) { return std::ceil(std::max(font.width(value.text), font.width(value.widest))); }

} // namespace

CanvasUi::Rect PreviewPositionCard::render(const PositionCardModel& model, const PreviewOverlayLayout& layout)
{
    const CanvasUi::Context& ui      = *CanvasUi::Context::current();
    const CanvasUi::Metrics& m       = ui.metrics();
    const CanvasUi::Theme&   t       = ui.theme();
    const CanvasUi::Font     regular = ui.regular_font();
    const CanvasUi::Font     bold    = ui.bold_font();
    const float              line    = std::round(regular.size());
    const float              pad_x   = m.px(CanvasUi::space<16>());
    const float              pad_y   = m.px(CanvasUi::space<8>());
    const float              gap     = m.px(CanvasUi::space<16>());
    const float              label_gap = m.px(CanvasUi::space<12>());
    const float              group_gap = m.px(CanvasUi::space<24>());
    const float              row_gap   = m.px(CanvasUi::space<4>());
    const float              rule_gap  = m.px(CanvasUi::space<8>());
    const float              toggle    = m.px(CanvasUi::space<24>());
    const float              space     = regular.width(" ");
    const float              dot       = std::round(0.7f * line);

    const std::string speed_label    = _u8L("Speed");
    const std::string filament_label = _u8L("Filament");
    const std::string profile_label  = _u8L("Speed profile");
    const std::string no_profile     = _u8L("No speed profile for this move");

    std::array<float, 3> axis_w;
    for (size_t i = 0; i < 3; ++i)
        axis_w[i] = slot_width(regular, model.position[i]);
    const float axis_label_w = regular.width("X ");
    const float position_w   = 3.f * axis_label_w + axis_w[0] + axis_w[1] + axis_w[2] + 4.f * space;
    const float speed_value_w = slot_width(regular, model.speed);
    const float speed_w       = regular.width(speed_label) + space + speed_value_w;
    const float filament_num_w = slot_width(regular, model.filament);
    const float filament_w = model.filament_color ? regular.width(filament_label) + 2.f * space + dot + filament_num_w : 0.f;
    const float swatch_w   = model.swatch ? dot + space : 0.f;
    const float detail_w   = slot_width(regular, model.detail);
    const float profile_button_w = std::ceil(CanvasUi::button_width(m, CanvasUi::FontMeasure(regular), profile_label, CanvasUi::ButtonSize::Sm));
    const float profile_w = std::ceil(std::max({m.px(CanvasUi::space<240>()), regular.width(model.profile_title), regular.width(no_profile)}));
    // TRN The button of the position card that lists the groups of properties left out for lack of room: their count.
    const std::string more_widest = format(_L_PLURAL("%1% more", "%1% more", 4), 4);
    CanvasUi::ButtonOptions more_options;
    more_options.size        = CanvasUi::ButtonSize::Sm;
    more_options.opens_popup = true;
    const float       more_w = std::ceil(CanvasUi::button_width(m, CanvasUi::FontMeasure(regular), more_widest, more_options));

    std::vector<GroupSize> sizes;
    for (const PositionCardGroup& group : model.groups)
        sizes.push_back(group_size(group, regular, bold, label_gap));

    MovePanelWidths widths;
    widths.available      = layout.panel_width(FLT_MAX) - 2.f * pad_x;
    widths.fixed          = toggle + gap + speed_w + gap + swatch_w + detail_w + (model.filament_color ? gap + filament_w : 0.f);
    widths.position       = position_w;
    widths.spacing        = gap;
    widths.group_spacing  = group_gap;
    widths.profile_button = m_unfolded ? profile_button_w : 0.f;
    widths.profile_chart  = m_unfolded ? profile_w : 0.f;
    widths.more_button    = more_w;
    for (const GroupSize& size : sizes)
        widths.groups.push_back(size.width);
    const MovePanelVisibility visible      = fit_move_panel(widths);
    const bool                show_profile = m_unfolded && visible.show_profile;
    const bool                show_chart   = show_profile && m_profile;
    const size_t              hidden       = model.groups.size() - std::min(model.groups.size(), visible.visible_groups);

    float row_w = widths.fixed + (visible.show_position ? gap + position_w : 0.f) + (show_profile ? gap + profile_button_w : 0.f);
    float body_w = 0.f;
    size_t rows  = 0;
    for (size_t i = 0; i < visible.visible_groups && i < model.groups.size(); ++i) {
        body_w += (i > 0 ? group_gap : 0.f) + sizes[i].width;
        rows = std::max(rows, model.groups[i].rows.size());
    }
    if (show_chart)
        body_w += group_gap + profile_w;
    if (hidden > 0)
        body_w += group_gap + more_w;
    const float body_h  = m_unfolded ? line + float(rows) * (line + row_gap) : 0.f;
    const float row_h   = std::max(line, toggle);
    const float width   = layout.panel_width(std::ceil(std::max(row_w, body_w) + 2.f * pad_x));
    const float height  = pad_y + (m_unfolded ? body_h + 2.f * rule_gap + m.outline : 0.f) + row_h + pad_y;

    CanvasUi::CardStyle style;
    style.pivot   = CanvasUi::Point(0.f, 1.f);
    style.padding = 0.f;
    const CanvasUi::Card    card("##position_card", CanvasUi::Point(layout.panel_left(width), layout.band_bottom - layout.gap), CanvasUi::Size(width, height),
                                 style);
    const CanvasUi::Painter paint = card.painter();
    const CanvasUi::Rect    r     = card.rect();
    const float             left  = r.left + pad_x;

    const auto draw_group = [&](const PositionCardGroup& group, const GroupSize& size, float x, float y) {
        paint.text(bold, CanvasUi::Point(x, y), t.muted_foreground, group.title);
        for (const PositionCardRow& row : group.rows) {
            y += line + row_gap;
            paint.text(regular, CanvasUi::Point(x, y), t.muted_foreground, row.label);
            paint.text(regular, CanvasUi::Point(x + size.width - regular.width(row.value.text), y), t.foreground, row.value.text);
        }
    };

    float row_top = r.top + pad_y;
    if (m_unfolded) {
        float x = left;
        for (size_t i = 0; i < visible.visible_groups && i < model.groups.size(); ++i) {
            draw_group(model.groups[i], sizes[i], x, row_top);
            x += sizes[i].width + group_gap;
            if (i == 1 && show_chart) {
                const std::string& title = model.profile_available ? model.profile_title : profile_label;
                paint.text(regular, CanvasUi::Point(x, row_top), t.muted_foreground, title);
                if (!model.profile_available)
                    paint.text(regular, CanvasUi::Point(x + 0.5f * (profile_w - regular.width(no_profile)), row_top + 0.5f * body_h), t.muted_foreground,
                               no_profile);
                x += profile_w + group_gap;
            }
        }
        if (hidden > 0) {
            const float button_h = CanvasUi::button_height(m, CanvasUi::ButtonSize::Sm);
            const float button_y = std::round(row_top + line);
            CanvasUi::place(CanvasUi::Point(std::round(x), button_y));
            CanvasUi::ButtonOptions more;
            more.size      = CanvasUi::ButtonSize::Sm;
            more.width     = more_w;
            more.opens_popup = true;
            more.open        = CanvasUi::popup_open("##more_move_details");
            // TRN The button of the position card that lists the groups of properties left out for lack of room: their count.
            if (CanvasUi::button("##more", format(_L_PLURAL("%1% more", "%1% more", hidden), hidden), more))
                CanvasUi::open_popup("##more_move_details");
            float hidden_w = 0.f;
            size_t hidden_rows = 0;
            for (size_t i = visible.visible_groups; i < model.groups.size(); ++i) {
                hidden_w += (i > visible.visible_groups ? group_gap : 0.f) + sizes[i].width;
                hidden_rows = std::max(hidden_rows, model.groups[i].rows.size());
            }
            CanvasUi::PopoverOptions options;
            options.content = CanvasUi::Size(hidden_w, line + float(hidden_rows) * (line + row_gap));
            const CanvasUi::Rect     trigger(std::round(x), button_y, std::round(x) + more_w, button_y + button_h);
            const CanvasUi::Popover  popover("##more_move_details", CanvasUi::Positioner::below(trigger, m.popup_side_offset), options);
            if (popover.open()) {
                const CanvasUi::Painter popup = CanvasUi::Painter::current();
                float                   px    = popover.content().left;
                for (size_t i = visible.visible_groups; i < model.groups.size(); ++i) {
                    const PositionCardGroup& group = model.groups[i];
                    float                    y     = popover.content().top;
                    popup.text(bold, CanvasUi::Point(px, y), t.muted_foreground, group.title);
                    for (const PositionCardRow& row : group.rows) {
                        y += line + row_gap;
                        popup.text(regular, CanvasUi::Point(px, y), t.muted_foreground, row.label);
                        popup.text(regular, CanvasUi::Point(px + sizes[i].width - regular.width(row.value.text), y), t.foreground, row.value.text);
                    }
                    px += sizes[i].width + group_gap;
                }
            }
        }
        row_top += body_h + rule_gap;
        paint.line(CanvasUi::Point(r.left + pad_x, std::round(row_top)), CanvasUi::Point(r.right - pad_x, std::round(row_top)), t.border, m.outline);
        row_top += m.outline + rule_gap;
    }

    const float text_y = std::round(row_top + 0.5f * (row_h - line));
    float       x      = left;
    CanvasUi::place(CanvasUi::Point(std::round(x), std::round(row_top + 0.5f * (row_h - toggle))));
    CanvasUi::ButtonOptions fold;
    fold.size    = CanvasUi::ButtonSize::Icon;
    fold.variant = CanvasUi::ButtonVariant::Ghost;
    fold.width   = toggle;
    fold.icon    = m_unfolded ? CanvasUi::Icon::ChevronDown : CanvasUi::Icon::ChevronUp;
    fold.on = m_unfolded;
    fold.tooltip = m_unfolded ? _u8L("Hide the move's properties") : _u8L("Show the move's properties");
    if (CanvasUi::button("##fold", "", fold))
        m_unfolded = !m_unfolded;
    x += toggle + gap;

    if (visible.show_position) {
        static const char* const axes[] = {"X ", "Y ", "Z "};
        float                    ax     = x;
        for (size_t i = 0; i < 3; ++i) {
            paint.text(regular, CanvasUi::Point(ax, text_y), model.axis_colors[i], axes[i]);
            ax += axis_label_w;
            paint.text(regular, CanvasUi::Point(ax + axis_w[i] - regular.width(model.position[i].text), text_y), t.foreground, model.position[i].text);
            ax += axis_w[i] + 2.f * space;
        }
        x += position_w + gap;
    }
    paint.text(regular, CanvasUi::Point(x, text_y), t.muted_foreground, speed_label);
    paint.text(regular, CanvasUi::Point(x + speed_w - regular.width(model.speed.text), text_y), t.foreground, model.speed.text);
    x += speed_w + gap;
    if (model.filament_color) {
        paint.text(regular, CanvasUi::Point(x, text_y), t.muted_foreground, filament_label);
        const float dot_x = x + regular.width(filament_label) + space;
        paint.fill_circle(CanvasUi::Point(dot_x + 0.5f * dot, text_y + 0.5f * line), 0.5f * dot, *model.filament_color);
        if (CanvasUi::contrast_ratio(*model.filament_color, t.card) < 3.f)
            paint.stroke_circle(CanvasUi::Point(dot_x + 0.5f * dot, text_y + 0.5f * line), 0.5f * dot, t.border, m.outline);
        paint.text(regular, CanvasUi::Point(x + filament_w - regular.width(model.filament.text), text_y), t.foreground, model.filament.text);
        x += filament_w + gap;
    }
    if (model.swatch) {
        paint.fill_rect(CanvasUi::Rect(x, text_y + 0.5f * (line - dot), x + dot, text_y + 0.5f * (line + dot)), *model.swatch, m.px(CanvasUi::Radius::sm));
        x += swatch_w;
    }
    paint.text(regular, CanvasUi::Point(x, text_y), t.foreground, model.detail.text);

    if (show_profile) {
        CanvasUi::place(CanvasUi::Point(std::round(r.right - pad_x - profile_button_w),
                                        std::round(row_top + 0.5f * (row_h - CanvasUi::button_height(m, CanvasUi::ButtonSize::Sm)))));
        CanvasUi::ButtonOptions profile;
        profile.size    = CanvasUi::ButtonSize::Sm;
        profile.width   = profile_button_w;
        profile.on = m_profile;
        if (CanvasUi::button("##profile", profile_label, profile))
            m_profile = !m_profile;
    }
    return r;
}

} // namespace GUI
} // namespace Slic3r
