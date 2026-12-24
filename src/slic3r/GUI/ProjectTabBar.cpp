#include "ProjectTabBar.hpp"

#include <algorithm>
#include <utility>

#include <wx/control.h>
#include <wx/dcbuffer.h>
#include <wx/dcgraph.h>
#include <wx/event.h>
#include <wx/settings.h>

#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "Widgets/Label.hpp"
#include "Widgets/StateColor.hpp"

namespace Slic3r { namespace GUI {

static wxColour themed(const char* light) { return StateColor::darkModeColorFor(wxColour(light)); }

ProjectTabBar::ProjectTabBar(wxWindow* parent, Plater* plater) : wxPanel(parent, wxID_ANY), m_plater(plater), m_icon(this, "tab_3d_active", 16)
{
    SetBackgroundStyle(wxBG_STYLE_PAINT);
    SetMinSize(wxSize(-1, FromDIP(36)));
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
        tabs.push_back({tab.name.empty() ? _L("Untitled") : tab.name, tab.printer, tab.dirty});
    const int active = m_plater->active_project_tab();
    if (tabs == m_tabs && active == m_active)
        return;
    m_tabs   = std::move(tabs);
    m_active = active;
    Refresh();
}

void ProjectTabBar::msw_rescale()
{
    SetMinSize(wxSize(-1, FromDIP(36)));
    m_icon.msw_rescale();
    Refresh();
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
        SetToolTip(m_tabs[hit.index].title + "\n" + m_tabs[hit.index].printer + (m_tabs[hit.index].dirty ? "\n" + _L("Unsaved changes") : wxString()));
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
