#include "ProjectTabBar.hpp"

#include <algorithm>
#include <utility>

#include <wx/control.h>
#include <wx/dcbuffer.h>
#include <wx/event.h>
#include <wx/settings.h>

#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StateColor.hpp"

namespace Slic3r { namespace GUI {

static wxColour themed(const char* light) { return StateColor::darkModeColorFor(wxColour(light)); }

ProjectTabBar::ProjectTabBar(wxWindow* parent, Plater* plater) : wxPanel(parent, wxID_ANY), m_plater(plater)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetMinSize(wxSize(-1, FromDIP(30)));
    Bind(wxEVT_PAINT, [this](wxPaintEvent&) { on_paint(); });
    Bind(wxEVT_SIZE, [this](wxSizeEvent& evt) { Refresh(); evt.Skip(); });
    Bind(wxEVT_MOTION, [this](wxMouseEvent& evt) { set_hovered(hit_test(evt.GetPosition())); });
    Bind(wxEVT_LEAVE_WINDOW, [this](wxMouseEvent&) { set_hovered({}); });
    Bind(wxEVT_LEFT_DOWN, [this](wxMouseEvent& evt) { on_click(hit_test(evt.GetPosition())); });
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
        tabs.push_back({(tab.dirty ? "*" : "") + (tab.name.empty() ? _L("Untitled") : tab.name), tab.printer});
    const int active = m_plater->active_project_tab();
    if (tabs == m_tabs && active == m_active)
        return;
    m_tabs   = std::move(tabs);
    m_active = active;
    Refresh();
}

wxRect ProjectTabBar::tab_rect(int index) const
{
    const wxSize size  = GetClientSize();
    const int    count = std::max(1, int(m_tabs.size()));
    const int    width = std::min(FromDIP(280), (size.x - size.y) / count);
    return {index * width, 0, width, size.y};
}

wxRect ProjectTabBar::close_rect(int index) const
{
    const wxRect tab  = tab_rect(index);
    const int    side = FromDIP(16);
    return {tab.GetRight() - side - FromDIP(6), (tab.height - side) / 2, side, side};
}

wxRect ProjectTabBar::add_rect() const
{
    const int height = GetClientSize().y;
    return {tab_rect(int(m_tabs.size())).x, 0, height, height};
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
        SetToolTip(m_tabs[hit.index].title + "\n" + m_tabs[hit.index].printer);
    else
        UnsetToolTip();
    Refresh();
}

void ProjectTabBar::on_click(const Hit& hit)
{
    // Later, as a switch can open a dialog, which must not run inside the mouse event.
    CallAfter([this, hit]() {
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
    wxAutoBufferedPaintDC dc(this);
    dc.SetBackground(wxBrush(themed("#EEEEEE")));
    dc.Clear();
    const int pad = FromDIP(10);
    for (int i = 0; i < int(m_tabs.size()); ++i) {
        const wxRect rect    = tab_rect(i);
        const bool   active  = i == m_active;
        const bool   hovered = m_hovered.index == i;
        if (active || hovered) {
            dc.SetPen(*wxTRANSPARENT_PEN);
            dc.SetBrush(wxBrush(themed(active ? "#FFFFFF" : "#F8F8F8")));
            dc.DrawRectangle(rect);
        }
        if (active) {
            dc.SetBrush(wxBrush(themed("#009688")));
            dc.DrawRectangle(rect.x, rect.GetBottom() - FromDIP(2) + 1, rect.width, FromDIP(2));
        }
        const bool show_close = active || hovered;
        const int  text_width = rect.width - 2 * pad - (show_close ? FromDIP(18) : 0);
        dc.SetFont(active ? Label::Body_13 : Label::Body_12);
        const wxString title = wxControl::Ellipsize(m_tabs[i].title, dc, wxELLIPSIZE_END, text_width);
        const wxSize   title_size = dc.GetTextExtent(title);
        dc.SetTextForeground(themed("#262E30"));
        dc.DrawText(title, rect.x + pad, (rect.height - title_size.y) / 2);
        const int left = text_width - title_size.x - FromDIP(8);
        if (left > FromDIP(30)) {
            dc.SetFont(Label::Body_12);
            const wxString printer = wxControl::Ellipsize(m_tabs[i].printer, dc, wxELLIPSIZE_END, left);
            dc.SetTextForeground(themed("#6B6B6B"));
            dc.DrawText(printer, rect.x + pad + title_size.x + FromDIP(8), (rect.height - dc.GetTextExtent(printer).y) / 2);
        }
        dc.SetPen(wxPen(themed("#CECECE")));
        dc.DrawLine(rect.GetRight(), FromDIP(6), rect.GetRight(), rect.height - FromDIP(6));
        if (show_close) {
            const wxRect close = close_rect(i).Deflate(FromDIP(4));
            const bool   hot   = m_hovered.part == Hit::Close && hovered;
            dc.SetPen(wxPen(themed(hot ? "#262E30" : "#6B6B6B"), FromDIP(hot ? 2 : 1)));
            dc.DrawLine(close.GetTopLeft(), close.GetBottomRight());
            dc.DrawLine(close.GetBottomLeft(), close.GetTopRight());
        }
    }
    const wxRect add    = add_rect();
    const wxPoint middle = add.GetPosition() + wxPoint(add.width / 2, add.height / 2);
    const int    arm    = FromDIP(5);
    dc.SetPen(wxPen(themed(m_hovered.part == Hit::Add ? "#009688" : "#6B6B6B"), FromDIP(2)));
    dc.DrawLine(middle.x - arm, middle.y, middle.x + arm, middle.y);
    dc.DrawLine(middle.x, middle.y - arm, middle.x, middle.y + arm);
}

}} // namespace Slic3r::GUI
