#include "OG_CustomCtrl.hpp"
#include "OptionsGroup.hpp"
#include "OptionStateRegistry.hpp"
#include "MarkdownTip.hpp"
#include "Plater.hpp"
#include "GUI_App.hpp"
#include "MsgDialog.hpp"

#include <libslic3r/PrintConfig.hpp>
#include <libslic3r/libslic3r.h>
#include <libslic3r/Utils.hpp>
#include <exception>
#include <slic3r/GUI/CustomHitTargets.hpp>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/stattext.h>
#include "slic3r/GUI/wxExtensions.hpp"
#include <cmath>
#include <wx/event.h>
#include <vector>
#include <wx/types.h>
#include <cassert>
#include "slic3r/GUI/Field.hpp"
#include <wx/dcclient.h>
#include <wx/dc.h>
#include <wx/colour.h>
#include <cstddef>
#include <string>
#include <wx/settings.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "slic3r/GUI/Widgets/TextInput.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "libslic3r/Config.hpp"
#include <algorithm>
#include <wx/utils.h>
#include <boost/algorithm/string/split.hpp>
#include "I18N.hpp"
#include <slic3r/GUI/Widgets/Label.hpp>
#include <wx/validate.h>

namespace Slic3r { namespace GUI {

 // BBS: modify param ui style
    constexpr int titleWidth = 20;
    constexpr int ctrlWidth = 50;

#define DISABLE_BLINKING
#define DISABLE_UNDO_SYS

static bool is_point_in_rect(const wxPoint& pt, const wxRect& rect)
{
    return  rect.GetLeft() <= pt.x && pt.x <= rect.GetRight() &&
            rect.GetTop() <= pt.y && pt.y <= rect.GetBottom();
}

static wxSize get_bitmap_size(const wxBitmap& bmp)
{
#ifdef __APPLE__
    return bmp.GetScaledSize();
#else
    return bmp.GetSize();
#endif
}

OG_CustomCtrl::OG_CustomCtrl(   wxWindow*            parent,
                                OptionsGroup*        og,
                                const wxPoint&       pos /* = wxDefaultPosition*/,
                                const wxSize&        size/* = wxDefaultSize*/,
                                const wxValidator&   val /* = wxDefaultValidator*/,
                                const wxString&      name/* = wxEmptyString*/) :
    wxPanel(parent, wxID_ANY, pos, size, /*wxWANTS_CHARS |*/ wxBORDER_NONE | wxTAB_TRAVERSAL),
    opt_group(og)
{
    if (!wxOSX)
        SetDoubleBuffered(true);// SetDoubleBuffered exists on Win and Linux/GTK, but is missing on OSX
    SetBackgroundColour(parent->GetBackgroundColour());

    // BBS: new font
    m_font = Label::Body_14;
    SetFont(m_font);
    m_em_unit = em_unit(m_parent);
    m_v_gap   = lround(1.2 * m_em_unit);
    m_v_gap2  = lround(0.8 * m_em_unit);
    m_h_gap   = lround(0.2 * m_em_unit);

    //m_bmp_mode_sz       = get_bitmap_size(create_scaled_bitmap("mode_simple", this, wxOSX ? 10 : 12));
    m_bmp_blinking_sz   = get_bitmap_size(create_scaled_bitmap("blank_16", this));

    if (const PresetBundle *bundle = wxGetApp().preset_bundle)
        m_multi_nozzle_mode_enabled = multi_nozzle_diameter_mode_enabled(bundle->project_config);
    init_ctrl_lines();// from og.lines()
    refresh_nozzle_mirror_context();

    this->Bind(wxEVT_PAINT,     &OG_CustomCtrl::OnPaint, this);
    this->Bind(wxEVT_MOTION,    &OG_CustomCtrl::OnMotion, this);
    this->Bind(wxEVT_LEFT_DOWN, &OG_CustomCtrl::OnLeftDown, this);
    this->Bind(wxEVT_LEAVE_WINDOW, &OG_CustomCtrl::OnLeaveWin, this);
}

// Studio (refresh_nozzle_mirror_context): the lines flagged nozzle_diameter_mirror can list every supported nozzle
// diameter in multi-diameter mode, whatever the nozzles installed or used.
void OG_CustomCtrl::refresh_nozzle_mirror_context()
{
    const PresetBundle *bundle = wxGetApp().preset_bundle;
    m_nozzle_mirror_enabled    = false;
    m_primary_nozzle_diameter  = 0.0;
    m_nozzle_diameters.clear();
    const bool has_mirror_lines = std::any_of(ctrl_lines.begin(), ctrl_lines.end(),
                                              [](const CtrlLine &line) { return line.og_line.nozzle_diameter_mirror; });
    if (has_mirror_lines && bundle != nullptr && multi_nozzle_diameter_mode_enabled(bundle->project_config)) {
        m_primary_nozzle_diameter = primary_nozzle_diameter(bundle->printers.get_edited_preset().config);
        m_nozzle_mirror_enabled   = m_primary_nozzle_diameter > EPSILON;
        if (m_nozzle_mirror_enabled)
            m_nozzle_diameters = {0.2, 0.4, 0.6, 0.8};
    }
    if (!m_nozzle_mirror_enabled)
        for (CtrlLine &line : ctrl_lines) {
            line.nozzle_mirror_expanded = false;
            line.rect_nozzle_mirror     = wxRect();
        }
}

void OG_CustomCtrl::init_ctrl_lines()
{
    const std::vector<Line>& og_lines = opt_group->get_lines();
    for (const Line& line : og_lines)
    {
        if (line.is_separator()) {
            ctrl_lines.emplace_back(CtrlLine(0, this, line));
            continue;
        }

        if (line.full_width && (
            // description line
            line.widget != nullptr ||
            // description line with widget (button)
            !line.get_extra_widgets().empty())
            )
            continue;

        const std::vector<Option>& option_set = line.get_options();
        wxCoord height;

        // if we have a single option with no label, no sidetext just add it directly to sizer
        if (option_set.size() == 1 && opt_group->label_width == 0 && option_set.front().opt.full_width &&
            option_set.front().opt.sidetext.size() == 0 && option_set.front().side_widget == nullptr &&
            line.get_extra_widgets().size() == 0)
        {
            height = m_bmp_blinking_sz.GetHeight() + m_v_gap;
            ctrl_lines.emplace_back(CtrlLine(height, this, line, true));
        }
        else if (opt_group->label_width != 0 && (!line.label.IsEmpty() || option_set.front().opt.gui_type == ConfigOptionDef::GUIType::legend) )
        {
            wxSize label_sz = GetTextExtent(line.label);
            if (opt_group->split_multi_line) {
                if (option_set.size() > 1) // BBS
                    height = (label_sz.y + m_v_gap2) * option_set.size() + m_v_gap - m_v_gap2;
                else
                    height = label_sz.y * (label_sz.GetWidth() > int(opt_group->label_width * m_em_unit) ? 2 : 1) + m_v_gap;
            } else {
                height = label_sz.y * (label_sz.GetWidth() > int(opt_group->label_width * m_em_unit) ? 2 : 1) + m_v_gap;
            }
            ctrl_lines.emplace_back(CtrlLine(height, this, line, false, opt_group->staticbox));
        }
        else
            assert(false);
    }
}

int OG_CustomCtrl::get_height(const Line& line)
{
    for (auto ctrl_line : ctrl_lines)
        if (&ctrl_line.og_line == &line)
            return ctrl_line.height;

    return 0;
}

wxPoint OG_CustomCtrl::get_pos(const Line& line, Field* field_in/* = nullptr*/)
{
    // BBS: new layout
    wxCoord v_pos = 0;
    wxCoord h_pos = get_title_width() * m_em_unit;

    auto correct_line_height = [](int& line_height, wxWindow* win)
    {
        int win_height = win->GetSize().GetHeight();
        if (line_height < win_height)
            line_height = win_height;
    };

    auto correct_horiz_pos = [this](int& h_pos, Field* field) {
        if (m_max_win_width > 0 && field->getWindow()) {
            int win_width = field->getWindow()->GetSize().GetWidth();
            if (dynamic_cast<CheckBox*>(field))
                win_width *= 0.5;
            h_pos += m_max_win_width - win_width;
        }
    };

    auto add_label_width = [&h_pos, this](CtrlLine &ctrl_line, wxString const & label, int label_width) {
        wxClientDC dc(this);
        dc.SetFont(m_font);
        wxString multiline_text;
        auto size = Label::split_lines(dc, label_width, label, multiline_text);
        if (label_width > 0) size.x = label_width;
        h_pos += size.x + m_h_gap;
        if (ctrl_line.height < size.y)
            ctrl_line.height = size.y;
    };

    auto add_buttons_width = [&h_pos] (int blinking_button_width) {
#ifndef DISABLE_BLINKING
#  ifndef DISABLE_UNDO_SYS
        h_pos += 3 * blinking_button_width;
#  else
        h_pos += 2 * blinking_button_width;
#  endif
#else
#  ifndef DISABLE_UNDO_SYS
        h_pos += 2 * blinking_button_width;
#  else
        h_pos += 1 * blinking_button_width;
#  endif
#endif
    };

    for (CtrlLine& ctrl_line : ctrl_lines) {
        if (&ctrl_line.og_line == &line)
        {
            // BBS: new layout
            // h_pos = m_bmp_mode_sz.GetWidth() + m_h_gap;
            const int blinking_button_width = m_bmp_blinking_sz.GetWidth() + m_h_gap;
            // A row toggle is drawn at the start of the row and keeps the act slot after the value:
            // a publish row shows the Tab's revert-to-saved icon there as any other row does.
            if (line.row_toggle)
                h_pos += row_toggle_width() + m_h_gap + toggle_gap();
            // A per-extruder icon on a row that also carries a toggle sits after the toggle, not
            // in the left margin the sidebar uses.
            if (line.row_toggle && line_has_multi_extruder_icon(line))
                h_pos += multi_extruder_width() + m_h_gap;

            if (line.near_label_widget_win) {
                wxSize near_label_widget_sz = line.near_label_widget_win->GetSize();
                if (field_in)
                    h_pos += near_label_widget_sz.GetWidth() + m_h_gap;
                else {
                    h_pos += m_h_gap; // ORCA fixes alignment of checkboxes on Setting Overrides page
                    break;
                }
            }

            wxString label = line.label;
            if (opt_group->label_width != 0)
                add_label_width(ctrl_line, label, opt_group->label_width * m_em_unit);

            if (line.widget) {
#ifndef DISABLE_BLINKING
                h_pos += (line.has_undo_ui() ? 3 : 1) * blinking_button_width;
#else
                // When blinking is disabled, widget lines still need to honour
                // option_label_at_right the same way regular lines do below.
                if (opt_group->option_label_at_right)
                    add_buttons_width(blinking_button_width);
#endif

                for (auto child : line.widget_sizer->GetChildren())
                    if (child->IsWindow())
                        correct_line_height(ctrl_line.height, child->GetWindow());
                break;
            }

            if (opt_group->option_label_at_right) // BBS: position buttons at right
                add_buttons_width(blinking_button_width);

            // If we have a single option with no sidetext
            const std::vector<Option>& option_set = line.get_options();
            if (option_set.size() == 1 && option_set.front().opt.sidetext.size() == 0 &&
                option_set.front().side_widget == nullptr && line.get_extra_widgets().size() == 0)
            {
                // BBS: new layout
                // h_pos += 3 * blinking_button_width;
                Field* field = opt_group->get_field(option_set.front().opt_id);
                correct_line_height(ctrl_line.height, field->getWindow());
                correct_horiz_pos(h_pos, field);
                break;
            }

            bool is_multioption_line = option_set.size() > 1;
            for (auto opt : option_set) {
                Field* field = opt_group->get_field(opt.opt_id);
                correct_line_height(ctrl_line.height, field->getWindow());

                if (!opt_group->option_label_at_right) { // BBS: position option label at right
                    ConfigOptionDef option = opt.opt;
                    // add label if any
                    if (is_multioption_line && !option.label.empty()) {
                        //!            To correct translation by context have to use wxGETTEXT_IN_CONTEXT macro from wxWidget 3.1.1
                        auto label = (option.label == L_CONTEXT("Top", "Layers") || option.label == L_CONTEXT("Bottom", "Layers")) ? _L_CONTEXT(option.label, "Layers") :
                                                                                                                                     _(option.label);
                        // BBS
                        // label += ":";
                        add_label_width(ctrl_line, label, opt_group->sublabel_width * m_em_unit);
                        h_pos += 8;
                    }

                }

                if (field == field_in) {
                    correct_horiz_pos(h_pos, field);
                    break;
                }
                if (opt_group->split_multi_line) {// BBS
                    v_pos += (ctrl_line.height - m_v_gap + m_v_gap2) / option_set.size();
                } else {
                    // BBS: new layout
                    h_pos += field->getWindow()->GetSize().x;
                    add_buttons_width(blinking_button_width);
                    if (option_set.size() == 1 && option_set.front().opt.full_width)
                        break;

                    // add sidetext if any
                    if (!field->combine_side_text() && (!opt.opt.sidetext.empty() || opt_group->sidetext_width > 0))
                        h_pos += opt_group->sidetext_width * m_em_unit + m_h_gap;

                    if (opt.opt_id != option_set.back().opt_id) //! istead of (opt != option_set.back())
                        h_pos += lround(0.6 * m_em_unit);
                }
            }
            break;
        }
        if (ctrl_line.is_visible)
            v_pos += ctrl_line.total_height();
    }

    return wxPoint(h_pos, v_pos);
}

// BBS: draw multi-line title
static void draw_title(wxDC& dc, wxPoint pos, const wxString& text, const wxColour* color, int width)
{
    wxString multiline_text;
    if (width > 0 && dc.GetTextExtent(text).x > width) {
        multiline_text = text;

        size_t idx = size_t(-1);
        size_t start = 0;
        for (size_t i = 0; i < multiline_text.Len(); i++)
        {
            if (multiline_text[i] == ' ')
            {
                if (dc.GetTextExtent(multiline_text.SubString(start, i)).x < width)
                    idx = i;
                else {
                    if (idx == size_t(-1))
                        idx = i;
                    multiline_text[idx] = '\n';
                    start = idx + 1;
                    idx = size_t(-1);
                }
            }
        }
        if (idx != size_t(-1))
            multiline_text[idx] = '\n';
    }

    if (!text.IsEmpty()) {
        const wxString& out_text = multiline_text.IsEmpty() ? text : multiline_text;
        wxCoord text_width, text_height;
        dc.GetMultiLineTextExtent(out_text, &text_width, &text_height);

        wxColour old_clr = dc.GetTextForeground();
        wxFont old_font = dc.GetFont();
        dc.SetTextForeground(color ? *color :
#ifdef _WIN32
            wxGetApp().get_label_clr_default());
#else
            wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT));
#endif /* _WIN32 */
        dc.DrawText(out_text, pos);
        dc.SetTextForeground(old_clr);
        dc.SetFont(old_font);

        if (width < 1)
            width = text_width;
    }
}

void OG_CustomCtrl::OnPaint(wxPaintEvent&)
{
    // case, when custom controll is destroyed but doesn't deleted from the evet loop
    if(!this->opt_group->custom_ctrl)
        return;

    // Studio: the lines of the options multi-diameter mode resolves per nozzle follow the mode of the project.
    const PresetBundle *bundle = wxGetApp().preset_bundle;
    const bool multi_nozzle_mode = bundle != nullptr && multi_nozzle_diameter_mode_enabled(bundle->project_config);
    if (multi_nozzle_mode != m_multi_nozzle_mode_enabled) {
        m_multi_nozzle_mode_enabled = multi_nozzle_mode;
        if (!m_multi_nozzle_refresh_pending) {
            m_multi_nozzle_refresh_pending = true;
            CallAfter([this]() {
                m_multi_nozzle_refresh_pending = false;
                for (CtrlLine& line : ctrl_lines)
                    line.update_field_visibility();
                Refresh();
            });
        }
    }
    // Studio: the nozzle diameter rows follow the mode and the printer; a change re-lays the lines out.
    const bool                had_mirror_enabled   = m_nozzle_mirror_enabled;
    const double              old_primary_diameter = m_primary_nozzle_diameter;
    const bool                had_expanded         = std::any_of(ctrl_lines.begin(), ctrl_lines.end(),
                                                                 [](const CtrlLine &line) { return line.nozzle_mirror_expanded; });
    refresh_nozzle_mirror_context();
    if (!m_nozzle_mirror_refresh_pending &&
        (had_mirror_enabled != m_nozzle_mirror_enabled || std::abs(old_primary_diameter - m_primary_nozzle_diameter) > EPSILON) &&
        (had_expanded || m_nozzle_mirror_enabled != had_mirror_enabled)) {
        m_nozzle_mirror_refresh_pending = true;
        CallAfter([this]() {
            m_nozzle_mirror_refresh_pending = false;
            recalculate_and_refresh();
        });
    }

    wxPaintDC dc(this);

    wxCoord h_pos = get_title_width() * m_em_unit + 4; // ORCA Align label with group title. StaticLine.cpp uses 18px for icon 5px for spacing. Spacing doesnt scales on messureSize()
    wxCoord v_pos = 0;
    // BBS: new layout
    if (!GetLabel().IsEmpty()) {
        dc.SetFont(Label::Head_16);
        wxColour color = StateColor::darkModeColorFor("#283436");
        draw_title(dc, {0, v_pos}, GetLabel(), &color, h_pos);
        dc.SetFont(m_font);
    }
    for (CtrlLine& line : ctrl_lines) {
        if (!line.is_visible)
            continue;
        line.render(dc, h_pos, v_pos);
        v_pos += line.total_height();
    }
}

void OG_CustomCtrl::OnMotion(wxMouseEvent& event)
{
    const wxPoint pos = event.GetLogicalPosition(wxClientDC(this));
    wxString tooltip;
    wxString availability;
    std::string markdowntip;

    // BBS: markdown tip
    CtrlLine* focusedLine = nullptr;
    // BBS

    bool suppress_hyperlinks = false;

    for (CtrlLine& line : ctrl_lines) {
        // A line that is not drawn or draws no toggle must drop its hover flag: its box is not
        // repainted, so a stale one would keep the toggle looking hovered.
        line.is_row_toggle_hover = line.is_visible && line.row_toggle() != nullptr &&
                                   is_point_in_rect(pos, line.rect_row_toggle);

        if (!line.is_visible) continue;
        line.is_focused = is_point_in_rect(pos, line.rect_label);
        // The first label or act-slot hit supplies the tooltip; keep walking only to settle every
        // line's hover and focus state in this same pass.
        if (focusedLine != nullptr || !tooltip.IsEmpty())
            continue;
        if (line.is_focused) {
            if (!suppress_hyperlinks && !line.og_line.label_path.empty())
                tooltip = OptionsGroup::get_url(line.og_line.label_path) + "\n\n";
            tooltip += line.og_line.label_tooltip;
            if (m_option_state_registry) {
                std::vector<wxString> reasons;
                for (const Option& option : line.og_line.get_options()) {
                    const std::string& key = option.opt.opt_key.empty() ? option.opt_id : option.opt.opt_key;
                    wxString reason = m_option_state_registry->description(key);
                    if (!reason.empty() && std::find(reasons.begin(), reasons.end(), reason) == reasons.end()) {
                        reasons.push_back(reason);
                        if (!availability.empty())
                            availability += "\n\n";
                        availability += reason;
                    }
                }
            }
            // BBS: markdown tip
            focusedLine = &line;
            markdowntip = line.og_line.label.empty()
                ? line.og_line.get_options().front().opt_id : into_u8(line.og_line.label);
            markdowntip.erase(0, markdowntip.find_last_of('#') + 1);
            // BBS
            continue;
        }

        size_t undo_icons_cnt = line.rects_undo_icon.size();
        assert(line.rects_undo_icon.size() == line.rects_undo_to_sys_icon.size());
        const std::vector<Option>& option_set = line.og_line.get_options();
        for (size_t opt_idx = 0; opt_idx < undo_icons_cnt; opt_idx++) {
            const std::string& opt_key = option_set[opt_idx].opt_id;
            if (is_point_in_rect(pos, line.rects_undo_icon[opt_idx])) {
                if (line.og_line.has_undo_ui())
                    tooltip = *line.og_line.undo_tooltip();
                else if (Field* field = opt_group->get_field(opt_key))
                    tooltip = *field->undo_tooltip();
                break;
            }
            if (is_point_in_rect(pos, line.rects_undo_to_sys_icon[opt_idx])) {
                if (line.og_line.has_undo_ui())
                    tooltip = *line.og_line.undo_to_sys_tooltip();
                else if (Field* field = opt_group->get_field(opt_key))
                    tooltip = *field->undo_to_sys_tooltip();
                break;
            }
            if (opt_idx < line.rects_edit_icon.size() && is_point_in_rect(pos, line.rects_edit_icon[opt_idx])) {
                if (Field* field = opt_group->get_field(opt_key); field && field->has_edit_ui())
                    tooltip = *field->edit_tooltip();
                break;
            }
        }
        // Studio: the mirrored per-nozzle value boxes are read-only and derived from the value of the line.
        if (tooltip.IsEmpty() && line.og_line.nozzle_diameter_mirror && !option_set.empty()) {
            for (const wxRect &rect : line.rects_nozzle_mirror_values)
                if (is_point_in_rect(pos, rect)) {
                    const std::string &mirror_key = option_set.front().opt.opt_key;
                    if (mirror_key == "initial_layer_print_height")
                        tooltip = _L("Read-only, automatically calculated from the base initial layer height");
                    else if (mirror_key == "layer_height")
                        tooltip = _L("Read-only, automatically calculated from the base layer height");
                    else
                        tooltip = _L("Read-only, automatically calculated from the base value");
                    break;
                }
        }
    }

    // Set tooltips with information for each icon
    // BBS: markdown tip
    if (!markdowntip.empty()) {
        wxWindow* window = GetGrandParent();
        assert(focusedLine);
        wxPoint pos2 = { 250, focusedLine->rect_label.y };
        pos2 = ClientToScreen(pos2);
        if (MarkdownTip::ShowTip(markdowntip, into_u8(tooltip), pos2, into_u8(availability))) {
            tooltip.clear();
            availability.clear();
        }
    }
    else {
        MarkdownTip::ShowTip(markdowntip, "", {tooltip.empty() ? 0 : 1, 0});
    }
    if (!availability.empty())
        tooltip = availability + "\n\n" + tooltip;
    if (GetToolTipText() != tooltip)
        this->SetToolTip(tooltip);
    // BBS

    Refresh();
    Update();
    event.Skip();
}

void OG_CustomCtrl::OnLeftDown(wxMouseEvent& event)
{
    const wxPoint pos = event.GetLogicalPosition(wxClientDC(this));

    refresh_nozzle_mirror_context();
    for (CtrlLine &line : ctrl_lines) {
        if (line.is_visible && line.og_line.nozzle_diameter_mirror && m_nozzle_mirror_enabled &&
            !line.rect_nozzle_mirror.IsEmpty() && is_point_in_rect(pos, line.rect_nozzle_mirror)) {
            line.nozzle_mirror_expanded = !line.nozzle_mirror_expanded;
            recalculate_and_refresh();
            return;
        }
    }

    for (const CtrlLine& line : ctrl_lines) {
        if (!line.is_visible) continue;
        if (line.launch_browser())
            return;
        if (RowToggle* toggle = line.row_toggle(); toggle != nullptr && is_point_in_rect(pos, line.rect_row_toggle)) {
            if (toggle->enabled) {
                toggle->checked = !toggle->checked;
                if (toggle->on_change)
                    toggle->on_change(toggle->checked);
                Refresh();
                Update();
            }
            event.Skip();
            return;
        }
        size_t undo_icons_cnt = line.rects_undo_icon.size();
        assert(line.rects_undo_icon.size() == line.rects_undo_to_sys_icon.size());

        const std::vector<Option>& option_set = line.og_line.get_options();
        for (size_t opt_idx = 0; opt_idx < undo_icons_cnt; opt_idx++) {
            const std::string& opt_key = option_set[opt_idx].opt_id;
            if (is_point_in_rect(pos, line.rects_undo_icon[opt_idx])) {
                if (line.og_line.has_undo_ui()) {
                    if (ConfigOptionsGroup* conf_OG = dynamic_cast<ConfigOptionsGroup*>(line.ctrl->opt_group))
                        conf_OG->back_to_initial_value(opt_key);
                }
                else if (Field* field = opt_group->get_field(opt_key))
                    field->on_back_to_initial_value();
                event.Skip();
                return;
            }
            if (is_point_in_rect(pos, line.rects_undo_to_sys_icon[opt_idx])) {
                if (line.og_line.has_undo_ui()) {
                    if (ConfigOptionsGroup* conf_OG = dynamic_cast<ConfigOptionsGroup*>(line.ctrl->opt_group))
                        conf_OG->back_to_sys_value(opt_key);
                }
                else if (Field* field = opt_group->get_field(opt_key))
                    field->on_back_to_sys_value();
                event.Skip();
                return;
            }

            if (opt_idx < line.rects_edit_icon.size() && is_point_in_rect(pos, line.rects_edit_icon[opt_idx])) {
                if (Field* field = opt_group->get_field(opt_key))
                    field->on_edit_value();
                event.Skip();
                return;
            }
        }
    }

    SetFocusIgnoringChildren();
}

void OG_CustomCtrl::OnLeaveWin(wxMouseEvent& event)
{
    for (CtrlLine& line : ctrl_lines) {
        line.is_focused = false;
        line.is_row_toggle_hover = false;
    }

    // BBS: markdown tip
    MarkdownTip::ShowTip("", "", {});

    Refresh();
    Update();
    event.Skip();
}

bool OG_CustomCtrl::update_visibility(ConfigOptionMode mode)
{
    // BBS: new layout
    wxCoord    h_pos = (ctrlWidth + get_title_width() - titleWidth) * m_em_unit;
    wxCoord    h_pos2 = get_title_width() * m_em_unit;
    wxCoord    v_pos = 0;

    bool has_visible_lines = false;
    for (CtrlLine& line : ctrl_lines) {
        line.update_visibility(mode);
        if (line.is_visible) {
            v_pos += (wxCoord)line.total_height();

            if (!line.is_separator()) { // Ignore separators
                has_visible_lines = true;
            }
        }
    }
    // BBS: multi-line title
    SetFont(Label::Head_16);
    wxSize label_sz = GetTextExtent(GetLabel());
    SetFont(m_font);
    auto lineHeight = label_sz.y;
    while (label_sz.x > h_pos2) {
        label_sz.x -= h_pos2;
        label_sz.y += lineHeight;
    }
    if (v_pos < label_sz.y) v_pos = label_sz.y;

    this->SetMinSize(wxSize(h_pos, v_pos));

    return has_visible_lines;
}

// BBS: call by Tab/Page
void OG_CustomCtrl::fixup_items_positions()
{
    if (GetParent() == nullptr || GetPosition().y + GetSize().y < GetParent()->GetSize().y)
        return;
    for (CtrlLine& line : ctrl_lines) {
        line.correct_items_positions();
    }
}

void OG_CustomCtrl::correct_window_position(wxWindow* win, const Line& line, Field* field/* = nullptr*/)
{
    wxPoint pos = get_pos(line, field);
    int line_height = get_height(line);
    if (opt_group->split_multi_line) { // BBS
        if (line.get_options().size() > 1)
            line_height = (line_height - m_v_gap + m_v_gap2) / line.get_options().size();
    }
    pos.y += std::max(0, int(0.5 * (line_height - win->GetSize().y)));
    win->SetPosition(pos);
};

void OG_CustomCtrl::correct_widgets_position(wxSizer* widget, const Line& line, Field* field/* = nullptr*/) {
    auto children = widget->GetChildren();
    wxPoint line_pos = get_pos(line, field);
    int line_height = get_height(line);
    for (auto child : children)
        if (child->IsWindow()) {
            wxPoint pos = line_pos;
            wxSize  sz = child->GetWindow()->GetSize();
            pos.y += std::max(0, int(0.5 * (line_height - sz.y)));
            if (line.extra_widget_sizer && widget == line.extra_widget_sizer)
                pos.x += m_h_gap;
            child->GetWindow()->SetPosition(pos);
            line_pos.x += sz.x + m_h_gap;
        }
};

void OG_CustomCtrl::init_max_win_width()
{
    if (opt_group->ctrl_horiz_alignment == wxALIGN_RIGHT && m_max_win_width == 0)
        for (CtrlLine& line : ctrl_lines) {
            if (int max_win_width = line.get_max_win_width();
                m_max_win_width < max_win_width)
                m_max_win_width = max_win_width;
        }
}

int OG_CustomCtrl::get_title_width()
{
    if (!GetLabel().IsEmpty())
        return titleWidth;
    else
        return 2;
}

void OG_CustomCtrl::set_max_win_width(int max_win_width)
{
    if (m_max_win_width == max_win_width)
        return;
    m_max_win_width = max_win_width;
    for (CtrlLine& line : ctrl_lines)
        line.correct_items_positions();

    GetParent()->Layout();
}


void OG_CustomCtrl::msw_rescale()
{
#ifdef __WXOSX__
    return;
#endif
    // BBS: new font
    m_font = Label::Body_14;
    SetFont(m_font);
    m_em_unit   = em_unit(m_parent);
    m_v_gap     = lround(1.2 * m_em_unit);
    m_v_gap2    = lround(0.8 * m_em_unit);
    m_h_gap     = lround(0.2 * m_em_unit);

    //m_bmp_mode_sz = create_scaled_bitmap("mode_simple", this, wxOSX ? 10 : 12).GetSize();
    m_bmp_blinking_sz = create_scaled_bitmap("blank_16", this).GetSize();
    if (m_bmp_multi_extruder.bmp().IsOk())
        m_bmp_multi_extruder.msw_rescale();
    for (ScalableBitmap* bmp : { &m_bmp_check_on, &m_bmp_check_off, &m_bmp_check_on_focused, &m_bmp_check_off_focused,
                                 &m_bmp_check_on_disabled, &m_bmp_check_off_disabled })
        if (bmp->bmp().IsOk())
            bmp->msw_rescale();

    m_max_win_width = 0;

    wxCoord    h_pos = (ctrlWidth + get_title_width() - titleWidth) * m_em_unit;
    wxCoord    h_pos2 = get_title_width() * m_em_unit;
    wxCoord    v_pos = 0;
    for (CtrlLine& line : ctrl_lines) {
        line.msw_rescale();
        if (line.is_visible)
            v_pos += (wxCoord)line.total_height();
    }
    // BBS: multi-line title
    SetFont(Label::Head_16);
    wxSize label_sz = GetTextExtent(GetLabel());
    SetFont(m_font);
    auto lineHeight = label_sz.y;
    while (label_sz.x > h_pos2) {
        label_sz.x -= h_pos2;
        label_sz.y += lineHeight;
    }
    if (v_pos < label_sz.y) v_pos = label_sz.y;
    // BBS: new layout
    this->SetMinSize(wxSize(h_pos, v_pos));

    GetParent()->Layout();
}

void OG_CustomCtrl::recalculate_and_refresh()
{
    refresh_nozzle_mirror_context();
    wxCoord h_pos  = (ctrlWidth + get_title_width() - titleWidth) * m_em_unit;
    wxCoord h_pos2 = get_title_width() * m_em_unit;
    wxCoord v_pos  = 0;
    for (CtrlLine &line : ctrl_lines) {
        if (!line.is_visible)
            continue;
        line.correct_items_positions();
        v_pos += line.total_height();
    }
    SetFont(Label::Head_16);
    wxSize label_sz = GetTextExtent(GetLabel());
    SetFont(m_font);
    auto lineHeight = label_sz.y;
    while (label_sz.x > h_pos2) {
        label_sz.x -= h_pos2;
        label_sz.y += lineHeight;
    }
    if (v_pos < label_sz.y) v_pos = label_sz.y;
    this->SetMinSize(wxSize(h_pos, v_pos));
    Refresh();
    // The page scrolls: lay it out up to the scrolled window, whose virtual size follows the new height.
    for (wxWindow *parent = GetParent(); parent != nullptr; parent = parent->GetParent()) {
        parent->Layout();
        if (auto *scrolled = dynamic_cast<wxScrolledWindow *>(parent)) {
            scrolled->FitInside();
            break;
        }
    }
}

void OG_CustomCtrl::refresh_nozzle_mirror_values(const t_config_option_key &opt_id)
{
    const bool has_mirror_lines = std::any_of(ctrl_lines.begin(), ctrl_lines.end(),
                                              [](const CtrlLine &line) { return line.og_line.nozzle_diameter_mirror; });
    if (!has_mirror_lines)
        return;
    if (!opt_id.empty() && std::none_of(ctrl_lines.begin(), ctrl_lines.end(), [&opt_id](const CtrlLine &line) {
            const auto &options = line.og_line.get_options();
            return line.og_line.nozzle_diameter_mirror && !options.empty() && options.front().opt_id == opt_id;
        }))
        return;
    wxCoord old_height = 0;
    for (const CtrlLine &line : ctrl_lines)
        old_height += line.total_height();
    refresh_nozzle_mirror_context();
    wxCoord new_height = 0;
    for (const CtrlLine &line : ctrl_lines)
        new_height += line.total_height();
    if (old_height != new_height)
        recalculate_and_refresh();
    else
        Refresh();
}

void OG_CustomCtrl::sys_color_changed()
{
    if (m_bmp_multi_extruder.bmp().IsOk())
        m_bmp_multi_extruder.msw_rescale();
}

OG_CustomCtrl::CtrlLine::CtrlLine(  wxCoord         height,
                                    OG_CustomCtrl*  ctrl,
                                    const Line&     og_line,
                                    bool            draw_just_act_buttons /* = false*/,
                                    bool            draw_mode_bitmap/* = true*/):
    height(height),
    ctrl(ctrl),
    og_line(og_line),
    draw_just_act_buttons(draw_just_act_buttons),
    draw_mode_bitmap(draw_mode_bitmap)
{

    for (size_t i = 0; i < og_line.get_options().size(); i++) {
        rects_undo_icon.emplace_back(wxRect());
        rects_undo_to_sys_icon.emplace_back(wxRect());
    }
}

int OG_CustomCtrl::CtrlLine::get_max_win_width()
{
    int max_win_width = 0;
    if (!draw_just_act_buttons) {
        const std::vector<Option>& option_set = og_line.get_options();
        for (auto opt : option_set) {
            Field* field = ctrl->opt_group->get_field(opt.opt_id);
            if (field && field->getWindow())
                max_win_width = field->getWindow()->GetSize().GetWidth();
        }
    }

    return max_win_width;
}

void OG_CustomCtrl::CtrlLine::correct_items_positions()
{
    if (draw_just_act_buttons || !is_visible)
        return;

    if (og_line.near_label_widget_win)
        ctrl->correct_window_position(og_line.near_label_widget_win, og_line);
    if (og_line.widget_sizer)
        ctrl->correct_widgets_position(og_line.widget_sizer, og_line);
    if (og_line.extra_widget_sizer)
        ctrl->correct_widgets_position(og_line.extra_widget_sizer, og_line);

    const std::vector<Option>& option_set = og_line.get_options();
    for (auto opt : option_set) {
        Field* field = ctrl->opt_group->get_field(opt.opt_id);
        if (!field)
            continue;
        if (field->getSizer())
            ctrl->correct_widgets_position(field->getSizer(), og_line, field);
        else if (field->getWindow())
            ctrl->correct_window_position(field->getWindow(), og_line, field);
    }
}

void OG_CustomCtrl::CtrlLine::msw_rescale()
{
    // if we have a single option with no label, no sidetext
    if (draw_just_act_buttons)
        height = get_bitmap_size(create_scaled_bitmap("empty")).GetHeight();

    if (ctrl->opt_group->label_width != 0 && !og_line.label.IsEmpty()) {
        wxSize label_sz = ctrl->GetTextExtent(og_line.label);
        if (ctrl->opt_group->split_multi_line) { // BBS
            const std::vector<Option> &option_set = og_line.get_options();
            if (option_set.size() > 1)
                height = (label_sz.y + ctrl->m_v_gap2) * option_set.size() + ctrl->m_v_gap - ctrl->m_v_gap2;
            else
                height = label_sz.y * (label_sz.GetWidth() > int(ctrl->opt_group->label_width * ctrl->m_em_unit) ? 2 : 1) + ctrl->m_v_gap;
        } else {
            height = label_sz.y * (label_sz.GetWidth() > int(ctrl->opt_group->label_width * ctrl->m_em_unit) ? 2 : 1) + ctrl->m_v_gap;
        }
    }

    correct_items_positions();
}

void OG_CustomCtrl::CtrlLine::update_visibility(ConfigOptionMode mode)
{
    if (og_line.is_separator())
        return;
    const std::vector<Option>& option_set = og_line.get_options();

    // Widget-only lines (no options appended) are always visible unless explicitly hidden.
    if (option_set.empty()) {
        is_visible = og_line.toggle_visible;
        if (og_line.near_label_widget_win)
            og_line.near_label_widget_win->Show(is_visible);
        if (og_line.widget_sizer)
            og_line.widget_sizer->ShowItems(is_visible);
        if (og_line.extra_widget_sizer)
            og_line.extra_widget_sizer->ShowItems(is_visible);
        correct_items_positions();
        return;
    }

    const ConfigOptionMode& line_mode = option_set.front().opt.mode;
    is_visible = og_line.toggle_visible && line_mode <= mode;

    if (draw_just_act_buttons)
        return;

    if (og_line.near_label_widget_win)
        og_line.near_label_widget_win->Show(is_visible);
    if (og_line.widget_sizer)
        og_line.widget_sizer->ShowItems(is_visible);
    if (og_line.extra_widget_sizer)
        og_line.extra_widget_sizer->ShowItems(is_visible);

    update_field_visibility();
    correct_items_positions();
}

wxCoord OG_CustomCtrl::CtrlLine::total_height() const
{
    if (og_line.nozzle_diameter_mirror && nozzle_mirror_expanded && ctrl->m_nozzle_mirror_enabled)
        return height * wxCoord(1 + ctrl->m_nozzle_diameters.size());
    return height;
}

// Studio (render_nozzle_mirrors): a triangle left of the label expands one read-only row per supported nozzle
// diameter, with the value that nozzle prints with: a line width as the engine resolves it for that nozzle, a layer
// height scaled from the primary nozzle.
void OG_CustomCtrl::CtrlLine::render_nozzle_mirrors(wxDC& dc, wxCoord h_pos, wxCoord v_pos, Field* field)
{
    rects_nozzle_mirror_values.clear();
    if (!og_line.nozzle_diameter_mirror || !ctrl->m_nozzle_mirror_enabled) {
        rect_nozzle_mirror = wxRect();
        return;
    }

    const int arrow_size = std::max(4, ctrl->m_em_unit / 3);
    const int arrow_x    = h_pos - lround(1.2 * ctrl->m_em_unit);
    const int arrow_y    = v_pos + (height - arrow_size) / 2;
    rect_nozzle_mirror   = wxRect(arrow_x - 4, arrow_y - 4, arrow_size + 8, arrow_size + 8);

    wxPoint arrow[3];
    if (nozzle_mirror_expanded) {
        arrow[0] = wxPoint(arrow_x, arrow_y);
        arrow[1] = wxPoint(arrow_x + arrow_size, arrow_y);
        arrow[2] = wxPoint(arrow_x + arrow_size / 2, arrow_y + arrow_size);
    } else {
        arrow[0] = wxPoint(arrow_x, arrow_y);
        arrow[1] = wxPoint(arrow_x, arrow_y + arrow_size);
        arrow[2] = wxPoint(arrow_x + arrow_size, arrow_y + arrow_size / 2);
    }
    const wxBrush  old_brush      = dc.GetBrush();
    const wxPen    old_pen        = dc.GetPen();
    const wxColour old_text_color = dc.GetTextForeground();
    const wxFont   old_font       = dc.GetFont();
    auto restore = [&]() {
        dc.SetBrush(old_brush);
        dc.SetPen(old_pen);
        dc.SetFont(old_font);
        dc.SetTextForeground(old_text_color);
    };
    const wxColour muted = StateColor::darkModeColorFor(wxColour("#909090"));
    dc.SetBrush(wxBrush(muted));
    dc.SetPen(wxPen(muted));
    dc.DrawPolygon(3, arrow);

    auto *config_group = dynamic_cast<ConfigOptionsGroup *>(ctrl->opt_group);
    const DynamicPrintConfig *config = config_group != nullptr ? config_group->get_config() : nullptr;
    if (!nozzle_mirror_expanded || field == nullptr || field->getWindow() == nullptr || config == nullptr) {
        restore();
        return;
    }

    const std::string &opt_key       = og_line.get_options().front().opt.opt_key;
    const bool         is_line_width = opt_key == "line_width" ||
                                       (opt_key.size() > 11 && opt_key.compare(opt_key.size() - 11, 11, "_line_width") == 0);
    const double       authored      = is_line_width || config->option(opt_key) == nullptr ? 0. : config->option(opt_key)->getFloat();

    const wxWindow *parent_window = field->getWindow();
    const wxSize    box_size      = parent_window->GetSize();
    const int       box_x         = parent_window->GetPosition().x;
    const wxColour  box_color     = StateColor::darkModeColorFor(wxColour("#F7F7F7"));
    const wxColour  border_color  = StateColor::darkModeColorFor(wxColour("#DBDBDB"));

    // Reuse the geometry of the field's TextInput so the value and unit columns line up with it.
    const ::TextInput *text_input = dynamic_cast<const ::TextInput *>(parent_window);
    const wxTextCtrl  *text_ctrl  = text_input ? text_input->GetTextCtrl() : nullptr;
    const wxPoint      text_pos   = text_ctrl ? text_ctrl->GetPosition() : wxPoint(ctrl->m_em_unit / 2, 0);
    const wxSize       text_size  = text_ctrl ? text_ctrl->GetSize() : box_size;
    int text_margin_x = 0;
    if (text_ctrl) {
        const wxPoint margins = text_ctrl->GetMargins();
        if (margins.x > 0)
            text_margin_x = margins.x;
    }
    const wxFont   unit_font = parent_window->GetFont();
    const wxString unit_text = _(og_line.get_options().front().opt.sidetext);
    for (size_t i = 0; i < ctrl->m_nozzle_diameters.size(); ++i) {
        dc.SetFont(ctrl->m_font);
        const double   diameter       = ctrl->m_nozzle_diameters[i];
        const int      row_y          = v_pos + height * wxCoord(i + 1);
        const wxString diameter_label = from_u8(format_diameter_to_str(diameter)) + "mm " + _L("nozzle");
        const wxSize   label_size     = dc.GetTextExtent(diameter_label);
        dc.SetTextForeground(muted);
        dc.DrawText(diameter_label, h_pos + lround(1.5 * ctrl->m_em_unit), row_y + (height - label_size.y) / 2);

        const int box_y = row_y + (height - box_size.y) / 2;
        dc.SetBrush(wxBrush(box_color));
        dc.SetPen(wxPen(border_color));
        dc.DrawRoundedRectangle(box_x, box_y, box_size.x, box_size.y, 3);
        rects_nozzle_mirror_values.emplace_back(box_x, box_y, box_size.x, box_size.y);

        double value = 0.;
        try {
            value = is_line_width ? Flow::resolve_extrusion_width_for_nozzle(opt_key, *config, float(ctrl->m_primary_nozzle_diameter),
                                                                             float(diameter), true) :
                                    authored * diameter / ctrl->m_primary_nozzle_diameter;
        } catch (const std::exception &) {
            continue;
        }
        const wxString value_text = double_to_string(value);
        const wxSize   value_size = dc.GetTextExtent(value_text);
        dc.DrawText(value_text, box_x + text_pos.x + text_margin_x, box_y + text_pos.y + (text_size.y - value_size.y) / 2);

        dc.SetFont(unit_font);
        const wxSize unit_size = dc.GetTextExtent(unit_text);
        const int unit_x = text_ctrl ? box_x + text_pos.x + text_size.x : box_x + box_size.x - unit_size.x - ctrl->m_em_unit / 2;
        const int unit_y = text_ctrl ? box_y + (box_size.y + text_size.y) / 2 - unit_size.y : box_y + (box_size.y - unit_size.y) / 2;
        dc.DrawText(unit_text, unit_x, unit_y);
    }
    restore();
}

bool OG_CustomCtrl::CtrlLine::multi_nozzle_auto_active() const
{
    if (!ctrl->m_multi_nozzle_mode_enabled || og_line.is_separator())
        return false;
    const std::vector<Option>& option_set = og_line.get_options();
    return option_set.size() == 1 && is_multi_nozzle_auto_option(option_set.front().opt_id);
}

void OG_CustomCtrl::CtrlLine::update_field_visibility()
{
    if (og_line.is_separator() || draw_just_act_buttons)
        return;
    const bool show_field = is_visible && !multi_nozzle_auto_active();
    for (auto opt : og_line.get_options()) {
        Field* field = ctrl->opt_group->get_field(opt.opt_id);
        if (!field)
            continue;

        if (field->getSizer()) {
            auto children = field->getSizer()->GetChildren();
            for (auto child : children)
                if (child->IsWindow())
                    child->GetWindow()->Show(show_field);
        }
        else if (field->getWindow())
            field->getWindow()->Show(show_field);
    }
}

// Studio (render_multi_nozzle_auto): a muted "Auto" box drawn where the field sits, without undo icons.
void OG_CustomCtrl::CtrlLine::render_multi_nozzle_auto(wxDC& dc, Field* field)
{
    if (!multi_nozzle_auto_active() || field == nullptr)
        return;

    std::fill(rects_undo_icon.begin(), rects_undo_icon.end(), wxRect());
    std::fill(rects_undo_to_sys_icon.begin(), rects_undo_to_sys_icon.end(), wxRect());
    std::fill(rects_edit_icon.begin(), rects_edit_icon.end(), wxRect());

    wxPoint box_pos;
    wxSize  box_size;
    if (field->getWindow() != nullptr) {
        box_pos  = field->getWindow()->GetPosition();
        box_size = field->getWindow()->GetSize();
    } else if (field->getSizer() != nullptr) {
        box_pos  = field->getSizer()->GetPosition();
        box_size = field->getSizer()->GetSize();
    } else
        return;

    const wxBrush  old_brush      = dc.GetBrush();
    const wxPen    old_pen        = dc.GetPen();
    const wxColour old_text_color = dc.GetTextForeground();
    const wxString text           = _L("Auto");
    dc.SetFont(ctrl->m_font);
    const wxSize text_size = dc.GetTextExtent(text);
    dc.SetBrush(wxBrush(StateColor::darkModeColorFor(wxColour("#F7F7F7"))));
    dc.SetPen(wxPen(StateColor::darkModeColorFor(wxColour("#DBDBDB"))));
    dc.DrawRoundedRectangle(box_pos.x, box_pos.y, box_size.x, box_size.y, 3);
    dc.SetTextForeground(StateColor::darkModeColorFor(wxColour("#909090")));
    dc.DrawText(text, box_pos.x + ctrl->m_em_unit / 2, box_pos.y + (box_size.y - text_size.y) / 2);
    dc.SetBrush(old_brush);
    dc.SetPen(old_pen);
    dc.SetTextForeground(old_text_color);
}

void OG_CustomCtrl::CtrlLine::render_separator(wxDC& dc, wxCoord v_pos)
{
    wxPoint begin(ctrl->m_h_gap, v_pos);
    wxPoint end(ctrl->GetSize().GetWidth() - ctrl->m_h_gap, v_pos);

    wxPen old_pen = dc.GetPen();
    // pen.SetColour(*wxLIGHT_GREY);
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.DrawLine(begin, end);
    dc.SetPen(old_pen);
}

void OG_CustomCtrl::CtrlLine::render(wxDC& dc, wxCoord h_pos, wxCoord v_pos)
{
    if (is_separator()) {
        render_separator(dc, v_pos);
        return;
    }
    // Rewrite the act-slot rectangles every paint: a row that stops drawing its marker must not
    // keep the previous paint's hit area, or an empty slot would still answer clicks and tooltips.
    std::fill(rects_undo_icon.begin(), rects_undo_icon.end(), wxRect());
    std::fill(rects_undo_to_sys_icon.begin(), rects_undo_to_sys_icon.end(), wxRect());

    Field* field = og_line.get_options().empty() ? nullptr :
                   ctrl->opt_group->get_field(og_line.get_options().front().opt_id);

    bool suppress_hyperlinks = false;
    if (draw_just_act_buttons) {
        // A full-width row (a G-code block) has no label column, so its toggle opens the row and
        // the editor keeps its own band below.
        if (og_line.row_toggle)
            draw_row_toggle(dc, wxPoint(h_pos, v_pos));
        //BBS: GUI refactor
        else if (field && field->undo_bitmap()) {
            // if (field)
            //  BBS: new layout
            const wxPoint pos = draw_act_bmps(dc, wxPoint(h_pos, v_pos), field->undo_to_sys_bitmap()->bmp(),
                                              field->undo_bitmap()->bmp(), field->blink());
            if (field->has_edit_ui())
                draw_edit_bmp(dc, pos, *field->edit_bitmap());
        }
        return;
    }

    const std::vector<Option>& option_set = og_line.get_options();
    render_nozzle_mirrors(dc, h_pos, v_pos, field);

    // ORCA draw multi_extruder icon to spacing before field lines so labels keep aligned. The Tab
    // marks the rows by a '#' in the option id; a caller that keys every row by a column sets
    // Line::multi_extruder instead.
    const bool is_multi_extruder = ctrl->line_has_multi_extruder_icon(og_line);

    // A row toggle opens the row: [checkbox] label ... value, in every section.
    const wxCoord row_start = h_pos;
    if (og_line.row_toggle)
        h_pos = draw_row_toggle(dc, wxPoint(h_pos, v_pos)).x;

    // The per-extruder icon keeps the sidebar's position: in the row's left margin, left of the
    // label, so the label column does not shift. A row with a publish checkbox draws it after the
    // checkbox instead, and the label moves right past it.
    if (is_multi_extruder) {
        ctrl->init_multi_extruder_bitmap();
        const wxBitmap& bmp    = ctrl->m_bmp_multi_extruder.bmp();
        const wxSize    bmp_sz = get_bitmap_size(bmp); // Logical size. GetWidth() returns physical pixels on macOS retina which pushes icon outside of control
        const wxCoord   icon_y = v_pos + lround((height - bmp_sz.GetHeight()) / 2);
        wxCoord         icon_x;
        if (og_line.row_toggle) {
            icon_x = h_pos;
            h_pos += bmp_sz.GetWidth() + ctrl->m_h_gap;
        } else {
            icon_x = std::max(0, row_start - bmp_sz.GetWidth() - ctrl->m_h_gap);
        }
        dc.DrawBitmap(bmp, icon_x, icon_y, true);
    }

    if (og_line.near_label_widget_win)
        h_pos += og_line.near_label_widget_win->GetSize().x + ctrl->m_h_gap;

    wxString label = og_line.label;
    wxColour blink_color = StateColor::darkModeColorFor("#009688");
    bool is_url_string = false;
    if (ctrl->opt_group->label_width != 0 && !label.IsEmpty()) {
        const wxColour* text_clr = field ? field->label_color() : og_line.label_color();
        for (const Option& opt : option_set) {
            Field* field = ctrl->opt_group->get_field(opt.opt_id);
            if (field && field->blink()) {
                text_clr = &blink_color;
                break;
            }
        }
        is_url_string = !suppress_hyperlinks && !og_line.label_path.empty();
        // BBS
        h_pos = draw_text(dc, wxPoint(h_pos, v_pos), label /* + ":" */, text_clr, h_pos + ctrl->opt_group->label_width * ctrl->m_em_unit - h_pos, is_url_string, true);
    }

    // If there's a widget, build it and set result to the correct position.
#ifndef DISABLE_BLINKING
    if (og_line.widget != nullptr) {
        draw_blinking_bmp(dc, wxPoint(h_pos, v_pos), og_line.blink);
        return;
    }
#endif

    // If we're here, we have more than one option or a single option with sidetext
    // so we need a horizontal sizer to arrange these things

    auto add_field_width = [&h_pos, this] (Field* field) {
        if (field) {
            if (field->getSizer())
            {
                auto children = field->getSizer()->GetChildren();
                for (auto child : children)
                    if (child->IsWindow())
                        h_pos += child->GetWindow()->GetSize().x + ctrl->m_h_gap;
            }
            else if (field->getWindow()) {
                h_pos += field->getWindow()->GetSize().x + ctrl->m_h_gap;
            }
        }
    };

    render_multi_nozzle_auto(dc, field);
    auto draw_buttons = [&h_pos, &dc, &v_pos, this](Field* field, size_t bmp_rect_id = 0) {
        // A publish row draws its revert icon only while its row is checked, enabled and its value
        // differs from the saved preset: an unchecked or disabled row's value is not editable, so
        // reverting it would change only the private preset while the real one keeps the edit. The
        // slot keeps its width and gets no hit rectangle, so values and units stay in their column
        // and the empty space is inert.
        if (og_line.row_toggle && field != nullptr &&
            (!og_line.row_toggle->enabled || !og_line.row_toggle->checked || !field->m_is_modified_value)) {
            if (field->undo_bitmap() != nullptr)
                h_pos += get_bitmap_size(field->undo_bitmap()->bmp()).GetWidth() + ctrl->m_h_gap;
            return;
        }
        // Studio: an "Auto" line has no undo icons.
        if (multi_nozzle_auto_active())
            return;
        if (field && field->undo_to_sys_bitmap()) {
            h_pos = draw_act_bmps(dc, wxPoint(h_pos, v_pos), field->undo_to_sys_bitmap()->bmp(), field->undo_bitmap()->bmp(), field->blink(), bmp_rect_id).x;
        }
#ifndef DISABLE_BLINKING
        else if (field && !field->undo_to_sys_bitmap() && field->blink())
            draw_blinking_bmp(dc, wxPoint(h_pos, v_pos), field->blink());
#endif
    };

    wxCoord h_pos2 = h_pos;
    // If we have a single option with no sidetext just add it directly to the grid sizer
    if (option_set.size() == 1 && option_set.front().opt.sidetext.size() == 0 &&
        option_set.front().side_widget == nullptr && og_line.get_extra_widgets().size() == 0)
    {
        // BBS: new layout
        if (ctrl->opt_group->option_label_at_right)
            draw_buttons(field);
        add_field_width(field);
        wxCoord h_pos3 = h_pos;
        if (!ctrl->opt_group->option_label_at_right)
            draw_buttons(field);
        // update width for full_width fields
        if (option_set.front().opt.full_width && field && field->getWindow())
            field->getWindow()->SetSize(std::max(ctrl->GetSize().x - h_pos2 + h_pos3 - h_pos - ctrl->m_em_unit * 3, 0), -1);
        return;
    }

    size_t bmp_rect_id = 0;
    bool is_multioption_line = option_set.size() > 1;
    for (const Option& opt : option_set) {
        field = ctrl->opt_group->get_field(opt.opt_id);
        ConfigOptionDef option = opt.opt;
        if (ctrl->opt_group->option_label_at_right)
            draw_buttons(field, bmp_rect_id++);
        if (ctrl->opt_group->option_label_at_right) // BBS
            add_field_width(field);
        // add label if any
        if (is_multioption_line && !option.label.empty()) {
            //!            To correct translation by context have to use wxGETTEXT_IN_CONTEXT macro from wxWidget 3.1.1
            label = (option.label == L_CONTEXT("Top", "Layers") || option.label == L_CONTEXT("Bottom", "Layers")) ?
                    _L_CONTEXT(option.label, "Layers") : _(option.label);
            //if (!ctrl->opt_group->option_label_at_right) // BBS
                //label += ":";

            if (is_url_string)
                is_url_string = false;
            else if(opt == option_set.front())
                is_url_string = !suppress_hyperlinks && !og_line.label_path.empty();
            wxColor c = StateColor::darkModeColorFor("#6B6B6B");
            h_pos = draw_text(dc, wxPoint(h_pos, v_pos), label, field ? (field->blink() ? &blink_color : &c) : nullptr, ctrl->opt_group->sublabel_width * ctrl->m_em_unit, is_url_string);
            h_pos += 8;
        }

        // BBS: new layout
        // add field
        if (option_set.size() == 1 && option_set.front().opt.full_width)
            break;
        if (!ctrl->opt_group->option_label_at_right) // BBS
            add_field_width(field);
        // add sidetext if any
        // BBS: new layout
        wxCoord offset = 0;
        if (!field->combine_side_text() && (!option.sidetext.empty() || ctrl->opt_group->sidetext_width > 0)) {
            wxCoord h_pos2 = h_pos + dc.GetTextExtent(_(option.sidetext)).x;
            h_pos = draw_text(dc, wxPoint(h_pos, v_pos), _(option.sidetext), nullptr, ctrl->opt_group->sidetext_width * ctrl->m_em_unit);
            offset = h_pos - h_pos2;
        }
        // BBS: new layout
        if (!ctrl->opt_group->option_label_at_right) {
            offset -= ctrl->m_h_gap; h_pos -= offset;
            draw_buttons(field, bmp_rect_id++);
            h_pos += offset;
        }

        if (opt.opt_id != option_set.back().opt_id) //! istead of (opt != option_set.back())
            h_pos += lround(0.6 * ctrl->m_em_unit);

        if (ctrl->opt_group->split_multi_line) { // BBS
            v_pos += (height - ctrl->m_v_gap + ctrl->m_v_gap2) / option_set.size();
            h_pos = h_pos2;
        }
    }
}

wxCoord OG_CustomCtrl::CtrlLine::draw_text(wxDC &dc, wxPoint pos, const wxString &text, const wxColour *color, int width, bool is_url/* = false*/, bool is_main/* = false*/)
{
    wxString multiline_text;
    auto size = Label::split_lines(dc, width, text, multiline_text);

    if (!text.IsEmpty()) {
        const wxString& out_text = multiline_text.IsEmpty() ? text : multiline_text;

        if (ctrl->opt_group->split_multi_line && !is_main) { // BBS
            const std::vector<Option> &option_set = og_line.get_options();
            pos.y = pos.y + lround(((height - ctrl->m_v_gap + ctrl->m_v_gap2) / option_set.size() - size.y) / 2);
        } else {
            pos.y = pos.y + lround((height - size.y) / 2);
        }
        if (width > 0 && is_main)
            rect_label = wxRect(pos, wxSize(size.x, size.y));

        wxColour old_clr = dc.GetTextForeground();
        wxFont old_font = dc.GetFont();
        wxColor clr_url = StateColor::darkModeColorFor("#009688");
        if (is_focused && is_url) {
        // temporary workaround for the OSX because of strange Bold font behavior on BigSerf
#ifdef __APPLE__
            dc.SetFont(old_font.Underlined());
#else
            dc.SetFont(old_font.Bold().Underlined());
#endif
            color = &clr_url;
        }
        dc.SetTextForeground(color ? *color :
#ifdef _WIN32
            wxGetApp().get_label_clr_default());
#else
            wxSystemSettings::GetColour(wxSYS_COLOUR_WINDOWTEXT));
#endif /* _WIN32 */
        dc.DrawText(out_text, pos);
        dc.SetTextForeground(old_clr);
        dc.SetFont(old_font);

        if (width < 1)
            width = size.x;
    }

    return pos.x + width + ctrl->m_h_gap;
}

wxPoint OG_CustomCtrl::CtrlLine::draw_blinking_bmp(wxDC& dc, wxPoint pos, bool is_blinking)
{
    wxBitmap bmp_blinking = create_scaled_bitmap(is_blinking ? "blank_16" : "empty", ctrl);
    wxCoord h_pos = pos.x;
    wxCoord v_pos = pos.y + lround((height - get_bitmap_size(bmp_blinking).GetHeight()) / 2);

    dc.DrawBitmap(bmp_blinking, h_pos, v_pos);

    int bmp_dim = get_bitmap_size(bmp_blinking).GetWidth();

    h_pos += bmp_dim + ctrl->m_h_gap;
    return wxPoint(h_pos, v_pos);
}

wxPoint OG_CustomCtrl::CtrlLine::draw_act_bmps(wxDC& dc, wxPoint pos, const wxBitmap& bmp_undo_to_sys, const wxBitmap& bmp_undo, bool is_blinking, size_t rect_id, bool is_main)
{
#ifndef DISABLE_BLINKING
    pos = draw_blinking_bmp(dc, pos, is_blinking);
#else
    if (ctrl->opt_group->split_multi_line && !is_main) { // BBS
        const std::vector<Option> &option_set = og_line.get_options();
        if (option_set.size() > 1)
            pos.y += lround(((height - ctrl->m_v_gap + ctrl->m_v_gap2) / option_set.size() - get_bitmap_size(bmp_undo).GetHeight()) / 2);
        else
            pos.y += lround((height - get_bitmap_size(bmp_undo).GetHeight()) / 2);
    } else {
        pos.y += lround((height - get_bitmap_size(bmp_undo).GetHeight()) / 2);
    }
#endif
    wxCoord h_pos = pos.x - ctrl->m_h_gap;  // Orca: adjust position to the left
    wxCoord v_pos = pos.y;

#ifndef DISABLE_UNDO_SYS
    //BBS: GUI refactor
    dc.DrawBitmap(bmp_undo_to_sys, h_pos, v_pos);

    int bmp_dim = get_bitmap_size(bmp_undo_to_sys).GetWidth();
    rects_undo_to_sys_icon[rect_id] = wxRect(h_pos, v_pos, bmp_dim, bmp_dim);

    h_pos += bmp_dim + ctrl->m_h_gap;
#endif
    dc.DrawBitmap(og_line.undo_to_sys ? bmp_undo_to_sys : bmp_undo, h_pos, v_pos);

    int bmp_dim2 = get_bitmap_size(bmp_undo).GetWidth();
    (og_line.undo_to_sys ? rects_undo_to_sys_icon[rect_id] : rects_undo_icon[rect_id]) = wxRect(h_pos, v_pos, bmp_dim2, bmp_dim2);

    h_pos += bmp_dim2 + ctrl->m_h_gap;

    return wxPoint(h_pos, v_pos);
}

// Paints the opt-in row toggle, using the same bitmaps ::CheckBox uses. Returns the x the
// following columns continue from.
wxPoint OG_CustomCtrl::CtrlLine::draw_row_toggle(wxDC& dc, wxPoint pos)
{
    const RowToggle* toggle = row_toggle();
    if (toggle == nullptr)
        return pos;

    ctrl->init_row_toggle_bitmaps();
    const ScalableBitmap* bmp = nullptr;
    if (!toggle->enabled)
        bmp = toggle->checked ? &ctrl->m_bmp_check_on_disabled : &ctrl->m_bmp_check_off_disabled;
    else if (is_row_toggle_hover)
        bmp = toggle->checked ? &ctrl->m_bmp_check_on_focused : &ctrl->m_bmp_check_off_focused;
    else
        bmp = toggle->checked ? &ctrl->m_bmp_check_on : &ctrl->m_bmp_check_off;

    // Same vertical centring draw_act_bmps uses for the undo icon. The toggle's own gap sits
    // between the box and whatever it shares the row with.
    const int     gap    = ctrl->toggle_gap();
    const wxSize  bmp_sz = get_bitmap_size(bmp->bmp());
    const wxCoord v_pos  = pos.y + lround((height - bmp_sz.GetHeight()) / 2);
    rect_row_toggle      = wxRect(pos.x, v_pos, bmp_sz.GetWidth(), bmp_sz.GetHeight());

    dc.DrawBitmap(bmp->bmp(), pos.x, v_pos);

    // Keep the following columns where get_pos() reserves them: the drawn box's width, then the
    // control's gap and the toggle's gap.
    return wxPoint(pos.x + bmp_sz.GetWidth() + ctrl->m_h_gap + gap, pos.y);
}

void OG_CustomCtrl::init_row_toggle_bitmaps()
{
    if (m_row_toggle_bitmaps_ready)
        return;
    m_bmp_check_on           = ScalableBitmap(this, "check_on", 18);
    m_bmp_check_off          = ScalableBitmap(this, "check_off", 18);
    m_bmp_check_on_focused   = ScalableBitmap(this, "check_on_focused", 18);
    m_bmp_check_off_focused  = ScalableBitmap(this, "check_off_focused", 18);
    m_bmp_check_on_disabled  = ScalableBitmap(this, "check_on_disabled", 18);
    m_bmp_check_off_disabled = ScalableBitmap(this, "check_off_disabled", 18);
    m_row_toggle_bitmaps_ready = true;
}

wxCoord OG_CustomCtrl::row_toggle_width()
{
    init_row_toggle_bitmaps();
    return get_bitmap_size(m_bmp_check_on.bmp()).GetWidth();
}

// The key a line's toggle is named by: its first option's id, or its English label for a line that
// holds no option.
static std::string row_toggle_name(const Line &line)
{
    return line.get_options().empty() ? into_u8(line.label_en) : line.get_options().front().opt_id;
}

std::vector<CustomHitTargets::Target> OG_CustomCtrl::hit_targets() const
{
    std::vector<Target> out;
    for (const CtrlLine &line : ctrl_lines) {
        // A row the tab's rule hides is not shown, so a tool cannot reach what it cannot see.
        const RowToggle *toggle = line.is_visible ? line.row_toggle() : nullptr;
        if (toggle == nullptr || line.rect_row_toggle.IsEmpty())
            continue;
        out.push_back(Target{row_toggle_name(line.og_line), line.og_line.label, line.rect_row_toggle, toggle->checked,
                             toggle->enabled});
    }
    return out;
}

bool OG_CustomCtrl::set_hit_target(const std::string &name, bool checked)
{
    for (CtrlLine &line : ctrl_lines) {
        if (!line.is_visible)
            continue;
        RowToggle *toggle = line.row_toggle();
        if (toggle == nullptr || !toggle->enabled || row_toggle_name(line.og_line) != name)
            continue;
        // The same path a click takes, so the row's own handler and the page's rules run.
        if (toggle->checked != checked) {
            toggle->checked = checked;
            if (toggle->on_change)
                toggle->on_change(checked);
            Refresh();
            Update();
        }
        return true;
    }
    return false;
}

void OG_CustomCtrl::init_multi_extruder_bitmap()
{
    if (!m_bmp_multi_extruder.bmp().IsOk())
        m_bmp_multi_extruder = ScalableBitmap(this, "multi_extruder");
}

bool OG_CustomCtrl::line_has_multi_extruder_icon(const Line& line) const
{
    // The Tab marks a per-extruder row by a '#' in the option id; a caller that keys every row by a
    // column sets Line::multi_extruder instead.
    if (line.multi_extruder)
        return true;
    if (!opt_group->draw_multi_extruder)
        return false;
    return std::any_of(line.get_options().begin(), line.get_options().end(), [](const Option& opt) {
        return opt.opt_id.find_last_of('#') != std::string::npos;
    });
}

wxCoord OG_CustomCtrl::multi_extruder_width()
{
    init_multi_extruder_bitmap();
    return get_bitmap_size(m_bmp_multi_extruder.bmp()).GetWidth();
}

wxCoord OG_CustomCtrl::CtrlLine::draw_edit_bmp(wxDC &dc, wxPoint pos, const wxBitmap& bmp_edit)
{
    const wxCoord h_pos = pos.x + ctrl->m_h_gap;
    const wxCoord v_pos = pos.y;
    const int bmp_w = bmp_edit.GetWidth();
    rects_edit_icon.emplace_back(wxRect(h_pos, v_pos, bmp_w, bmp_w));

    dc.DrawBitmap(bmp_edit, h_pos, v_pos);

    return h_pos + bmp_w + ctrl->m_h_gap;
}

bool OG_CustomCtrl::CtrlLine::launch_browser() const
{
    if (!is_focused || og_line.label_path.empty())
        return false;

    return OptionsGroup::launch_browser(og_line.label_path);
}

} // GUI
} // Slic3r
