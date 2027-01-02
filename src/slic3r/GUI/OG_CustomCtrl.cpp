#include "OG_CustomCtrl.hpp"
#include "OptionsGroup.hpp"
#include "OptionStateRegistry.hpp"
#include "MarkdownTip.hpp"
#include "Plater.hpp"
#include "GUI_App.hpp"
#include "MsgDialog.hpp"
#include "libslic3r/AppConfig.hpp"

#include <slic3r/GUI/CustomHitTargets.hpp>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/stattext.h>
#include "slic3r/GUI/wxExtensions.hpp"
#include <cmath>
#include <cstdlib>
#include <wx/event.h>
#include <vector>
#include <wx/types.h>
#include <cassert>
#include "slic3r/GUI/Field.hpp"
#include <wx/dcclient.h>
#include <wx/dc.h>
#include <wx/colour.h>
#include <cstddef>
#include <exception>
#include <string>
#include <wx/settings.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include "slic3r/GUI/GUI.hpp"
#include "libslic3r/Config.hpp"
#include <algorithm>
#include <wx/utils.h>
#include <boost/algorithm/string/split.hpp>
#include "I18N.hpp"
#include <slic3r/GUI/Widgets/Label.hpp>
#include <wx/validate.h>
#include <wx/cursor.h>
#include <wx/scrolwin.h>
#include <map>
#include <set>

namespace Slic3r { namespace GUI {

 // BBS: modify param ui style
    constexpr int titleWidth = 20;
    constexpr int ctrlWidth = 50;

#define DISABLE_BLINKING
#define DISABLE_UNDO_SYS

namespace {

// AppConfig key prefix of the label column adjustment, one key per scope.
const std::string LABEL_WIDTH_CONFIG_PREFIX = "settings_label_width_adjust_";
// Adjustment range in tenths of an em: a default 20 em column goes from 10 em to 60 em.
constexpr int LABEL_WIDTH_ADJUST_MIN = -100;
constexpr int LABEL_WIDTH_ADJUST_MAX = 400;
// Narrowest label column in tenths of an em, for groups whose own width is below the default.
constexpr int LABEL_WIDTH_MIN = 60;

std::map<std::string, int>& label_width_adjusts()
{
    static std::map<std::string, int> adjusts;
    return adjusts;
}

// Every live control, so a new label column width reaches the other groups of its scope.
std::set<Slic3r::GUI::OG_CustomCtrl*>& live_custom_ctrls()
{
    static std::set<Slic3r::GUI::OG_CustomCtrl*> ctrls;
    return ctrls;
}

} // namespace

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

    init_ctrl_lines();// from og.lines()

    this->Bind(wxEVT_PAINT,     &OG_CustomCtrl::OnPaint, this);
    this->Bind(wxEVT_MOTION,    &OG_CustomCtrl::OnMotion, this);
    this->Bind(wxEVT_LEFT_DOWN, &OG_CustomCtrl::OnLeftDown, this);
    this->Bind(wxEVT_LEAVE_WINDOW, &OG_CustomCtrl::OnLeaveWin, this);
    this->Bind(wxEVT_LEFT_UP,   &OG_CustomCtrl::OnLeftUp, this);
    this->Bind(wxEVT_LEFT_DCLICK, &OG_CustomCtrl::OnLeftDClick, this);
    this->Bind(wxEVT_MOUSE_CAPTURE_LOST, &OG_CustomCtrl::OnCaptureLost, this);

    live_custom_ctrls().insert(this);
}

OG_CustomCtrl::~OG_CustomCtrl()
{
    live_custom_ctrls().erase(this);
    if (HasCapture())
        ReleaseMouse();
}

int OG_CustomCtrl::label_width_adjust(const std::string& scope)
{
    if (scope.empty())
        return 0;
    auto& adjusts = label_width_adjusts();
    auto  it      = adjusts.find(scope);
    if (it == adjusts.end()) {
        int adjust = 0;
        if (AppConfig* config = wxGetApp().app_config; config != nullptr) {
            const std::string saved = config->get(LABEL_WIDTH_CONFIG_PREFIX + scope);
            try {
                if (!saved.empty())
                    adjust = std::clamp(std::stoi(saved), LABEL_WIDTH_ADJUST_MIN, LABEL_WIDTH_ADJUST_MAX);
            } catch (const std::exception&) {
                adjust = 0;
            }
        }
        it = adjusts.emplace(scope, adjust).first;
    }
    return it->second;
}

void OG_CustomCtrl::set_label_width_adjust(const std::string& scope, int adjust, bool commit)
{
    if (scope.empty())
        return;
    adjust = std::clamp(adjust, LABEL_WIDTH_ADJUST_MIN, LABEL_WIDTH_ADJUST_MAX);
    const bool changed = label_width_adjust(scope) != adjust;
    label_width_adjusts()[scope] = adjust;

    if (commit) {
        if (AppConfig* config = wxGetApp().app_config; config != nullptr &&
            config->get(LABEL_WIDTH_CONFIG_PREFIX + scope) != std::to_string(adjust))
            config->set(LABEL_WIDTH_CONFIG_PREFIX + scope, std::to_string(adjust));
    } else if (!changed) {
        return;
    }

    // A live drag lays out only what is on screen; the release lays out the hidden ones too. Tabs build only their
    // selected page, so the other pages pick the new width up when they are built.
    std::set<wxScrolledWindow*> pages;
    for (OG_CustomCtrl* ctrl : live_custom_ctrls()) {
        if (ctrl->opt_group == nullptr || ctrl->opt_group->label_width_scope != scope || !ctrl->can_resize_label_column() ||
            (!commit && !ctrl->IsShownOnScreen()))
            continue;
        wxWindow* page = ctrl->GetParent();
        while (page != nullptr && dynamic_cast<wxScrolledWindow*>(page) == nullptr)
            page = page->GetParent();
        if (page != nullptr && pages.insert(static_cast<wxScrolledWindow*>(page)).second)
            page->Freeze();
        ctrl->apply_label_width();
    }
    // Rows may wrap to a new height, so the page's groups move and its scroll range changes.
    for (wxScrolledWindow* page : pages) {
        page->Layout();
        page->FitInside();
        page->Thaw();
    }
}

int OG_CustomCtrl::label_width_px() const
{
    const int base = int(opt_group->label_width) * m_em_unit;
    if (!can_resize_label_column())
        return base;
    const int adjust = label_width_adjust(opt_group->label_width_scope);
    return std::max(LABEL_WIDTH_MIN * m_em_unit / 10, base + adjust * m_em_unit / 10);
}

bool OG_CustomCtrl::can_resize_label_column() const
{
    return opt_group != nullptr && opt_group->label_width != 0 && !opt_group->label_width_scope.empty();
}

wxCoord OG_CustomCtrl::labeled_line_height(const Line& line)
{
    const wxSize label_sz = GetTextExtent(line.label);
    return label_sz.y * (label_sz.GetWidth() > label_width_px() ? 2 : 1) + m_v_gap;
}

void OG_CustomCtrl::apply_label_width()
{
    for (CtrlLine& line : ctrl_lines) {
        // A split multi-option line is sized from its fields by update_split_rows(), not from its label.
        if (line.is_separator() || line.draw_just_act_buttons || line.split_row_height > 0)
            continue;
        if (!line.og_line.label.IsEmpty())
            line.height = labeled_line_height(line.og_line);
    }
    // get_pos() raises each line to its wrapped label and tallest window, in order, so the lines above are final
    // when a line is placed.
    for (CtrlLine& line : ctrl_lines)
        line.correct_items_positions();
    update_min_size();
    Refresh();
    if (wxWindow* parent = GetParent(); parent != nullptr)
        parent->Layout();
}

bool OG_CustomCtrl::is_on_label_edge(const wxPoint& pos) const
{
    if (!can_resize_label_column())
        return false;
    const int tolerance = std::max(3, m_em_unit / 2);
    for (const CtrlLine& line : ctrl_lines) {
        if (!line.is_visible || line.rect_label_column.IsEmpty())
            continue;
        const wxRect& col = line.rect_label_column;
        if (pos.y >= col.GetTop() && pos.y <= col.GetBottom() && std::abs(pos.x - col.GetRight()) <= tolerance)
            return true;
    }
    return false;
}

void OG_CustomCtrl::set_label_edge_hover(bool hover)
{
    if (m_label_edge_hover == hover)
        return;
    m_label_edge_hover = hover;
    SetCursor(hover ? wxCursor(wxCURSOR_SIZEWE) : wxNullCursor);
}

void OG_CustomCtrl::finish_label_drag()
{
    if (!m_label_drag)
        return;
    m_label_drag = false;
    if (opt_group != nullptr)
        set_label_width_adjust(opt_group->label_width_scope, label_width_adjust(opt_group->label_width_scope), true);
}

void OG_CustomCtrl::init_ctrl_lines()
{
    const std::vector<Line>& og_lines = opt_group->get_lines();
    for (const Line& line : og_lines)
    {
        if (line.is_separator()) {
            // ORCA: a separator is blank spacing between sub-groups, the section title already draws a line.
            ctrl_lines.emplace_back(CtrlLine(m_v_gap, this, line));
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
            height = labeled_line_height(line);
            ctrl_lines.emplace_back(CtrlLine(height, this, line, false, opt_group->staticbox));
            if (opt_group->split_multi_line && option_set.size() > 1) // BBS
                ctrl_lines.back().update_split_rows();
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
                add_label_width(ctrl_line, label, label_width_px());

            if (line.widget) {
                if (line.has_undo_ui() && opt_group->option_label_at_right)
                    add_buttons_width(blinking_button_width);
#ifndef DISABLE_BLINKING
                else if (!line.has_undo_ui())
                    h_pos += blinking_button_width;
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
                    v_pos += ctrl_line.split_row();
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
            v_pos += ctrl_line.height;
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
        v_pos += line.height;
    }

    // While the label column edge is hovered or dragged, mark it on every labeled row.
    if (m_label_edge_hover || m_label_drag) {
        wxPen old_pen = dc.GetPen();
        dc.SetPen(wxPen(StateColor::darkModeColorFor("#009688")));
        for (const CtrlLine& line : ctrl_lines)
            if (line.is_visible && !line.rect_label_column.IsEmpty())
                dc.DrawLine(line.rect_label_column.GetRight(), line.rect_label_column.GetTop(),
                            line.rect_label_column.GetRight(), line.rect_label_column.GetBottom() + 1);
        dc.SetPen(old_pen);
    }
}

void OG_CustomCtrl::OnMotion(wxMouseEvent& event)
{
    const wxPoint pos = event.GetLogicalPosition(wxClientDC(this));

    if (m_label_drag) {
        if (opt_group != nullptr && m_em_unit > 0) {
            const int delta = (pos.x - m_label_drag_start_x) * 10 / m_em_unit;
            set_label_width_adjust(opt_group->label_width_scope, m_label_drag_start_adjust + delta, false);
        }
        event.Skip();
        return;
    }
    set_label_edge_hover(is_on_label_edge(pos));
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

    if (is_on_label_edge(pos)) {
        m_label_drag              = true;
        m_label_drag_start_x      = pos.x;
        m_label_drag_start_adjust = label_width_adjust(opt_group->label_width_scope);
        MarkdownTip::ShowTip("", "", {});
        if (!HasCapture())
            CaptureMouse();
        return;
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
    if (!m_label_drag)
        set_label_edge_hover(false);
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

void OG_CustomCtrl::OnLeftUp(wxMouseEvent& event)
{
    if (m_label_drag) {
        if (HasCapture())
            ReleaseMouse();
        finish_label_drag();
        set_label_edge_hover(is_on_label_edge(event.GetLogicalPosition(wxClientDC(this))));
        Refresh();
    }
    event.Skip();
}

void OG_CustomCtrl::OnLeftDClick(wxMouseEvent& event)
{
    // A double click on the edge puts the column back to the groups' own widths.
    if (opt_group != nullptr && is_on_label_edge(event.GetLogicalPosition(wxClientDC(this)))) {
        set_label_width_adjust(opt_group->label_width_scope, 0, true);
        return;
    }
    event.Skip();
}

void OG_CustomCtrl::OnCaptureLost(wxMouseCaptureLostEvent&)
{
    finish_label_drag();
    set_label_edge_hover(false);
    Refresh();
}

bool OG_CustomCtrl::update_visibility(ConfigOptionMode mode)
{
    bool has_visible_lines = false;
    for (CtrlLine& line : ctrl_lines) {
        line.update_visibility(mode);
        if (line.is_visible && !line.is_separator()) // Ignore separators
            has_visible_lines = true;
    }
    update_min_size();

    return has_visible_lines;
}

void OG_CustomCtrl::update_min_size()
{
    // BBS: new layout
    wxCoord    h_pos = (ctrlWidth + get_title_width() - titleWidth) * m_em_unit;
    wxCoord    h_pos2 = get_title_width() * m_em_unit;
    wxCoord    v_pos = 0;

    for (const CtrlLine& line : ctrl_lines)
        if (line.is_visible)
            v_pos += (wxCoord)line.height;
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
        for (const CtrlLine& ctrl_line : ctrl_lines)
            if (&ctrl_line.og_line == &line) {
                if (ctrl_line.split_row_height > 0)
                    line_height = ctrl_line.split_row_height;
                break;
            }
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

    for (CtrlLine& line : ctrl_lines)
        line.msw_rescale();
    // BBS: new layout
    update_min_size();

    GetParent()->Layout();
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

    // The fields did not exist yet when the line was first sized.
    if (split_row_height > 0)
        update_split_rows();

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
    if (is_separator())
        height = ctrl->m_v_gap;

    // if we have a single option with no label, no sidetext
    if (draw_just_act_buttons)
        height = get_bitmap_size(create_scaled_bitmap("empty")).GetHeight();

    if (ctrl->opt_group->label_width != 0 && !og_line.label.IsEmpty()) {
        height = ctrl->labeled_line_height(og_line);
        if (split_row_height > 0) // BBS
            update_split_rows();
    }

    correct_items_positions();
}

void OG_CustomCtrl::CtrlLine::update_split_rows()
{
    const std::vector<Option>& option_set = og_line.get_options();
    // Each stacked row is as tall as a single-option line, so every row keeps the same spacing.
    split_row_height = ctrl->GetTextExtent(og_line.label).y + ctrl->m_v_gap;
    for (const Option& opt : option_set)
        if (Field* field = ctrl->opt_group->get_field(opt.opt_id); field && field->getWindow())
            split_row_height = std::max(split_row_height, field->getWindow()->GetSize().y);
    height = split_row_height * int(option_set.size());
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

    for (auto opt : option_set) {
        Field* field = ctrl->opt_group->get_field(opt.opt_id);
        if (!field)
            continue;

        if (field->getSizer()) {
            auto children = field->getSizer()->GetChildren();
            for (auto child : children)
                if (child->IsWindow())
                    child->GetWindow()->Show(is_visible);
        }
        else if (field->getWindow())
            field->getWindow()->Show(is_visible);
    }

    correct_items_positions();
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
        // A widget row has no Field, the search highlights the Line itself.
        if (og_line.widget && og_line.blink())
            text_clr = &blink_color;
        for (const Option& opt : option_set) {
            Field* field = ctrl->opt_group->get_field(opt.opt_id);
            if (field && field->blink()) {
                text_clr = &blink_color;
                break;
            }
        }
        is_url_string = !suppress_hyperlinks && !og_line.label_path.empty();
        const int label_width = ctrl->label_width_px();
        rect_label_column     = wxRect(h_pos, v_pos, label_width, height);
        // BBS
        h_pos = draw_text(dc, wxPoint(h_pos, v_pos), label /* + ":" */, text_clr, label_width, is_url_string, true);
    } else {
        rect_label_column = wxRect();
    }

    // Widget rows have no Field; use the line's undo state and reserve the same
    // space as get_pos(), so the widget cannot cover the icon or its hit area.
    if (og_line.widget != nullptr) {
        if (og_line.has_undo_ui()) {
            if (!ctrl->opt_group->option_label_at_right)
                for (auto* child : og_line.widget_sizer->GetChildren())
                    if (child->IsWindow())
                        h_pos += child->GetWindow()->GetSize().x + ctrl->m_h_gap;
            draw_act_bmps(dc, wxPoint(h_pos, v_pos), og_line.undo_to_sys_bitmap()->bmp(),
                          og_line.undo_bitmap()->bmp(), og_line.blink());
        }
#ifndef DISABLE_BLINKING
        else
            draw_blinking_bmp(dc, wxPoint(h_pos, v_pos), og_line.blink());
#endif
        return;
    }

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
            v_pos += split_row();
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
            pos.y = pos.y + lround((split_row() - size.y) / 2);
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
        if (split_row_height > 0)
            pos.y += lround((split_row_height - get_bitmap_size(bmp_undo).GetHeight()) / 2);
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
