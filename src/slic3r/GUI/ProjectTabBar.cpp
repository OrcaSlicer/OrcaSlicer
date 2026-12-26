#include "ProjectTabBar.hpp"

#include <algorithm>
#include <utility>
#include <vector>

#include <wx/colour.h>
#include <wx/control.h>
#include <wx/dcbuffer.h>
#include <wx/dcgraph.h>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/menu.h>
#include <wx/panel.h>
#include <wx/pen.h>
#include <wx/settings.h>
#include <wx/string.h>
#include <wx/textctrl.h>

#include "libslic3r/AppConfig.hpp"
#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StateColor.hpp"
#include "wxExtensions.hpp"

namespace Slic3r { namespace GUI {

static wxColour themed(const char* light) { return StateColor::darkModeColorFor(wxColour(light)); }

ProjectTabBar::ProjectTabBar(wxWindow* parent, Plater* plater) : wxPanel(parent, wxID_ANY), m_plater(plater), m_icon(this, "tab_3d_active", 16)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetMinSize(wxSize(-1, FromDIP(36)));
    Bind(wxEVT_PAINT, [this](wxPaintEvent&) { on_paint(); });
    Bind(wxEVT_SIZE, [this](wxSizeEvent& evt) { place_editor(); Refresh(); evt.Skip(); });
    Bind(wxEVT_MOTION, [this](wxMouseEvent& evt) { set_hovered(hit_test(evt.GetPosition())); });
    Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) { set_hovered({}); });
    Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& evt) { on_click(hit_test(evt.GetPosition())); });
    Bind(wxEVT_LEFT_DCLICK, [this](wxMouseEvent& evt) {
        const Hit hit = hit_test(evt.GetPosition());
        // Later, as the first click may still have to switch to the project.
        if (hit.part == Hit::Body)
            CallAfter([this, hit]() { start_rename(hit.index); });
    });
    Bind(wxEVT_RIGHT_UP, [this](wxMouseEvent& evt) {
        const Hit hit = hit_test(evt.GetPosition());
        if (hit.index >= 0)
            show_menu(hit.index);
    });
    Bind(wxEVT_MIDDLE_DOWN, [this](wxMouseEvent& evt) {
        Hit hit = hit_test(evt.GetPosition());
        if (hit.part == Hit::Body)
            on_click({Hit::Close, hit.index});
    });
    update();
}

void ProjectTabBar::update()
{
    std::vector<Tab> tabs;
    for (const Plater::ProjectTab& tab : m_plater->project_tabs())
        tabs.push_back({tab.name.empty() ? _L("Untitled") : tab.name, tab.printer, tab.dirty});
    const int active = m_plater->active_project_tab();
    // Projects that are already open must stay within reach when the option is turned off.
    const bool shown = tabs.size() > 1 || wxGetApp().app_config->get_bool("project_tabs");
    if (shown != IsShown()) {
        if (!shown)
            finish_rename(true);
        Show(shown);
        GetParent()->Layout();
    }
    if (tabs == m_tabs && active == m_active)
        return;
    // The tabs may have moved under the name being edited.
    if (tabs.size() != m_tabs.size())
        finish_rename(false);
    m_tabs   = std::move(tabs);
    m_active = active;
    Refresh();
}

void ProjectTabBar::msw_rescale()
{
    SetMinSize(wxSize(-1, FromDIP(36)));
    m_icon.msw_rescale();
    place_editor();
    Refresh();
}

void ProjectTabBar::show_menu(int index)
{
    wxMenu menu;
    append_menu_item(&menu, wxID_ANY, _L("Rename"), "", [this, index](wxCommandEvent&) { CallAfter([this, index]() { start_rename(index); }); });
    append_menu_item(&menu, wxID_ANY, _L("Close"), "", [this, index](wxCommandEvent&) { on_click({Hit::Close, index}); });
    PopupMenu(&menu);
}

void ProjectTabBar::start_rename(int index)
{
    finish_rename(true);
    if (index < 0 || index >= int(m_tabs.size()))
        return;
    m_renamed = index;
    m_editor  = new wxTextCtrl(this, wxID_ANY, m_tabs[index].title, wxDefaultPosition, wxDefaultSize, wxTE_PROCESS_ENTER | wxBORDER_NONE);
    m_editor->SetFont(Label::Body_13);
    m_editor->SetBackgroundColour(themed("#FFFFFF"));
    m_editor->SetForegroundColour(themed("#262E30"));
    // Later, as the editor must not be destroyed inside its own event. By then another name may be being edited.
    const auto finish = [this, editor = m_editor](bool keep) {
        CallAfter([this, editor, keep]() {
            if (m_editor == editor)
                finish_rename(keep);
        });
    };
    m_editor->Bind(wxEVT_TEXT_ENTER, [finish](wxCommandEvent&) { finish(true); });
    m_editor->Bind(wxEVT_KILL_FOCUS, [finish](wxFocusEvent& evt) {
        evt.Skip();
        finish(true);
    });
    m_editor->Bind(wxEVT_CHAR_HOOK, [finish](wxKeyEvent& evt) {
        if (evt.GetKeyCode() == WXK_ESCAPE)
            finish(false);
        else
            evt.Skip();
    });
    place_editor();
    m_editor->SetFocus();
    m_editor->SelectAll();
}

void ProjectTabBar::finish_rename(bool keep)
{
    if (m_editor == nullptr)
        return;
    // Hiding it can take the focus away, which would come back here.
    wxTextCtrl* editor = std::exchange(m_editor, nullptr);
    const int   index  = std::exchange(m_renamed, -1);
    const wxString name = editor->GetValue();
    editor->Hide();
    editor->Destroy();
    if (keep && name != m_tabs[index].title)
        m_plater->rename_project_tab(index, name);
    Refresh();
}

void ProjectTabBar::place_editor()
{
    if (m_editor == nullptr)
        return;
    const wxRect tab    = tab_rect(m_renamed);
    const int    left   = tab.x + FromDIP(10) + m_icon.GetBmpSize().x + FromDIP(4);
    const int    height = std::min(m_editor->GetBestSize().y, tab.height - FromDIP(4));
    m_editor->SetSize(left, tab.y + (tab.height - height) / 2, std::max(FromDIP(40), close_rect(m_renamed).x - FromDIP(6) - left), height);
}

wxRect ProjectTabBar::tab_rect(int index) const
{
    const wxSize size  = GetClientSize();
    const int    count = std::max(1, int(m_tabs.size()));
    const int    gap   = FromDIP(4);
    const int    width = std::min(FromDIP(290), (size.x - size.y - gap) / count);
    return {gap + index * width, gap, width - gap, size.y - 2 * gap};
}

wxRect ProjectTabBar::close_rect(int index) const
{
    const wxRect tab  = tab_rect(index);
    const int    side = FromDIP(16);
    return {tab.GetRight() - side - FromDIP(6), tab.y + (tab.height - side) / 2, side, side};
}

wxRect ProjectTabBar::add_rect() const
{
    const wxRect next = tab_rect(int(m_tabs.size()));
    return {next.x, next.y, next.height, next.height};
}

ProjectTabBar::Hit ProjectTabBar::hit_test(const wxPoint& pos) const
{
    for (int i = 0; i < int(m_tabs.size()); ++i)
        if (tab_rect(i).Contains(pos))
            return {close_rect(i).Contains(pos) ? Hit::Close : Hit::Body, i};
    return {add_rect().Contains(pos) ? Hit::Add : Hit::None, -1};
}

void ProjectTabBar::set_hovered(const Hit& hit)
{
    if (hit == m_hovered)
        return;
    m_hovered = hit;
    if (hit.part == Hit::Add)
        SetToolTip(_L("New project in a new tab"));
    else if (hit.part == Hit::Close)
        SetToolTip(_L("Close this project"));
    else if (hit.part == Hit::Body)
        SetToolTip(m_tabs[hit.index].title + "\n" + m_tabs[hit.index].printer + (m_tabs[hit.index].dirty ? "\n" + _L("Unsaved changes") : wxString()) +
                   "\n" + _L("Double-click to rename"));
    else
        UnsetToolTip();
    Refresh();
}

void ProjectTabBar::on_click(const Hit& hit)
{
    // Later, as a switch can open a dialog, which must not run inside the mouse event.
    CallAfter([this, hit]() {
        finish_rename(true);
        switch (hit.part) {
        case Hit::Body: m_plater->select_project_tab(hit.index); break;
        case Hit::Close: m_plater->close_project_tab(hit.index); break;
        case Hit::Add: m_plater->new_project_tab(); break;
        case Hit::None: return;
        }
        update();
    });
}

void ProjectTabBar::on_paint()
{
    wxAutoBufferedPaintDC buffer(this);
    // The bar has the color of the main tabs below it, which are dark in light mode too, so its text is always light.
    buffer.SetBackground(wxBrush(themed("#3B4446")));
    buffer.Clear();
    wxGCDC         dc(buffer);
    const wxColour bar    = themed("#3B4446");
    const wxColour accent = themed("#009688");
    const int      pad    = FromDIP(10);
    const int      radius = FromDIP(6);
    dc.SetPen(*wxTRANSPARENT_PEN);
    for (int i = 0; i < int(m_tabs.size()); ++i) {
        const Tab&   tab     = m_tabs[i];
        const wxRect rect    = tab_rect(i);
        const bool   active  = i == m_active;
        const bool   hovered = m_hovered.index == i;
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(wxBrush(active ? accent : bar.ChangeLightness(hovered ? 130 : 115)));
        dc.DrawRoundedRectangle(rect, radius);

        const wxSize icon = m_icon.GetBmpSize();
        dc.DrawBitmap(m_icon.bmp(), rect.x + pad, rect.y + (rect.height - icon.y) / 2, true);
        int       left  = rect.x + pad + icon.x + FromDIP(6);
        const int right = close_rect(i).x - FromDIP(6);
        if (tab.dirty) {
            const int dot = FromDIP(7);
            dc.SetBrush(wxBrush(wxColour("#FF6F00")));
            dc.DrawEllipse(left, rect.y + (rect.height - dot) / 2, dot, dot);
            left += dot + FromDIP(6);
        }
        dc.SetFont(active ? Label::Head_13 : Label::Body_13);
        const wxString title      = wxControl::Ellipsize(tab.title, dc, wxELLIPSIZE_END, std::max(0, right - left));
        const wxSize   title_size = dc.GetTextExtent(title);
        dc.SetTextForeground(wxColour(254, 254, 254));
        dc.DrawText(title, left, rect.y + (rect.height - title_size.y) / 2);
        left += title_size.x + FromDIP(8);
        if (right - left > FromDIP(30)) {
            dc.SetFont(Label::Body_12);
            const wxString printer = wxControl::Ellipsize(tab.printer, dc, wxELLIPSIZE_END, right - left);
            dc.SetTextForeground(active ? wxColour("#D5ECE9") : wxColour("#B8BEC0"));
            dc.DrawText(printer, left, rect.y + (rect.height - dc.GetTextExtent(printer).y) / 2);
        }
        if (active || hovered) {
            const wxRect close = close_rect(i);
            if (hovered && m_hovered.part == Hit::Close) {
                dc.SetBrush(wxBrush((active ? accent : bar).ChangeLightness(active ? 75 : 160)));
                dc.DrawRoundedRectangle(close, FromDIP(3));
            }
            const wxRect cross = wxRect(close).Deflate(FromDIP(4));
            dc.SetPen(wxPen(wxColour(254, 254, 254), FromDIP(1)));
            dc.DrawLine(cross.GetTopLeft(), cross.GetBottomRight());
            dc.DrawLine(cross.GetBottomLeft(), cross.GetTopRight());
        }
    }
    const wxRect add = add_rect();
    dc.SetPen(*wxTRANSPARENT_PEN);
    dc.SetBrush(wxBrush(m_hovered.part == Hit::Add ? accent : bar.ChangeLightness(115)));
    dc.DrawRoundedRectangle(add, radius);
    const wxPoint middle = add.GetPosition() + wxPoint(add.width / 2, add.height / 2);
    const int     arm    = FromDIP(5);
    dc.SetPen(wxPen(wxColour(254, 254, 254), FromDIP(2)));
    dc.DrawLine(middle.x - arm, middle.y, middle.x + arm, middle.y);
    dc.DrawLine(middle.x, middle.y - arm, middle.x, middle.y + arm);
}

}} // namespace Slic3r::GUI
