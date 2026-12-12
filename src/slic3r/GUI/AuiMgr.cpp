#include "AuiMgr.hpp"

#include "GUI_App.hpp"
#include "Mcp/WindowNames.hpp"
#ifdef __WXGTK__
#include "LinuxDisplayBackend.hpp"
#endif

#include <wx/aui/dockart.h>
#include <wx/aui/floatpane.h>
#include <wx/aui/framemanager.h>
#include <wx/colour.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/toplevel.h>
#include <wx/frame.h>

#include <cstddef>

namespace Slic3r { namespace GUI {

namespace {

// TODO: listen on dark ui change
class FloatFrame : public wxAuiFloatingFrame
{
public:
    // wxAUI gives the frame of a pane without a close button (a sidebar) no close box, which leaves a dead close
    // button in its title bar. Every frame gets a working one here: it closes a pane that can be closed, and docks
    // one that cannot.
    FloatFrame(wxWindow* parent, wxAuiManager* ownerMgr, const wxAuiPaneInfo& pane)
        : wxAuiFloatingFrame(parent, ownerMgr, pane, wxID_ANY,
                             wxRESIZE_BORDER | wxSYSTEM_MENU | wxCAPTION | wxCLOSE_BOX | wxFRAME_NO_TASKBAR |
                                 wxFRAME_FLOAT_ON_PARENT | wxCLIP_CHILDREN)
    {
        wxGetApp().UpdateFrameDarkUI(this);
        // Bound handlers run before wxAuiFloatingFrame's own, which closes the pane.
        Bind(wxEVT_CLOSE_WINDOW, [this, pane_window = pane.window](wxCloseEvent& evt) {
            wxAuiManager*  mgr     = GetOwnerManager();
            wxWindow*      managed = mgr != nullptr ? mgr->GetManagedWindow() : nullptr;
            wxAuiPaneInfo* info    = managed != nullptr ? &mgr->GetPane(pane_window) : nullptr;
            if (info == nullptr || !info->IsOk() || info->HasCloseButton() || !evt.CanVeto()) {
                evt.Skip();
                return;
            }
            evt.Veto();
            // Docking destroys this frame, so it waits until the close event is done with it.
            managed->CallAfter([managed, pane_window] {
                wxAuiManager* owner = wxAuiManager::GetManager(managed);
                if (owner == nullptr)
                    return;
                wxAuiPaneInfo& floating = owner->GetPane(pane_window);
                if (floating.IsOk() && floating.IsFloating()) {
                    floating.Dock();
                    owner->Update();
                }
            });
        });
    }
};

class CustomDockArt : public wxAuiDefaultDockArt
{
private:
    const int  gap    = 8;
    const int  radius = 2;

public:
    void DrawSash(wxDC& dc, wxWindow* window, int orientation, const wxRect& rect) override
    {
        dc.SetPen(*wxTRANSPARENT_PEN);
        dc.SetBrush(m_sashBrush);   // set by wxAUI_DOCKART_SASH_COLOUR
        dc.DrawRectangle(rect);

        const bool is_dark = wxGetApp().dark_mode();
        dc.SetBrush(wxBrush(wxColour(is_dark ? "#848484" : "#999999")));
        dc.SetPen(*wxTRANSPARENT_PEN);

        const int  cx  = rect.x + rect.width  / 2;
        const int  cy  = rect.y + rect.height / 2;
        const bool dir = orientation == wxVERTICAL;

        int g = window->FromDIP(gap);
        int r = window->FromDIP(radius);

        for (int i = -2; i <= 2; i++)
            dc.DrawCircle(cx + !dir * i * g, cy + dir * i * g, r);
    }

    void DrawCaption(wxDC& dc, wxWindow* window, const wxString& text, const wxRect& rect, wxAuiPaneInfo& pane) override
    {
        wxAuiDefaultDockArt::DrawCaption(dc, window, text, rect, pane);

#ifndef __LINUX__ // dragging titlebar not allowed on linux. so dots not needed
        const bool is_dark = wxGetApp().dark_mode();
        dc.SetBrush(wxBrush(wxColour(is_dark ? "#B8B8B8" : "#848484")));
        dc.SetPen(*wxTRANSPARENT_PEN);

        const int cx  = rect.x + rect.width  / 2;
        const int cy  = rect.y + rect.height / 2;

        int g = window->FromDIP(gap);
        int r = window->FromDIP(radius);

        for (int i = -1; i <= 1; i++)
             dc.DrawCircle(cx + i * g, cy, r);
#endif
    }
};

} // namespace

void AuiMgr::init(wxWindow* window)
{
    SetArtProvider(new CustomDockArt());
    SetManagedWindow(window);
    SetDockSizeConstraint(1, 1);
#ifdef __WXGTK__
    // Floating and its docking hints need global pointer positions and window moves, which Wayland does not provide.
    if (is_running_on_wayland())
        SetFlags(GetFlags() & ~wxAUI_MGR_ALLOW_FLOATING);
#endif
    GetArtProvider()->SetMetric(wxAUI_DOCKART_CAPTION_SIZE, 16);
    GetArtProvider()->SetMetric(wxAUI_DOCKART_PANE_BORDER_SIZE, 0); // remove frame border from sidebar
    GetArtProvider()->SetMetric(wxAUI_DOCKART_SASH_SIZE, 6);
    GetArtProvider()->SetMetric(wxAUI_DOCKART_GRADIENT_TYPE, wxAUI_GRADIENT_NONE);
    apply_color_mode();
}

void AuiMgr::apply_color_mode()
{
    const bool     is_dark    = wxGetApp().dark_mode();
    GetArtProvider()->SetColour(wxAUI_DOCKART_INACTIVE_CAPTION_COLOUR,      is_dark ? wxColour("#2D2D31") : wxColour("#FFFFFF")); // Titlebar
    GetArtProvider()->SetColour(wxAUI_DOCKART_INACTIVE_CAPTION_TEXT_COLOUR, is_dark ? wxColour("#EFEFF0") : wxColour("#262E30"));
    GetArtProvider()->SetColour(wxAUI_DOCKART_SASH_COLOUR,                  is_dark ? wxColour("#242428") : wxColour("#DBDBDB")); // Vertical resize line
    //GetArtProvider()->SetColour(wxAUI_DOCKART_BORDER_COLOUR, is_dark ? *wxBLACK : wxColour(165, 165, 165));
}

void AuiMgr::track_docked_size(wxWindow* window)
{
    window->Bind(wxEVT_IDLE, [this, window](wxIdleEvent& evt) {
        wxAuiPaneInfo& pane = GetPane(window);
        if (pane.IsOk() && pane.IsShown() && pane.IsDocked() && pane.rect.GetWidth() > 0 && pane.rect.GetHeight() > 0) {
            const bool horizontal = pane.dock_direction == wxAUI_DOCK_TOP || pane.dock_direction == wxAUI_DOCK_BOTTOM;
            pane.BestSize(horizontal ? pane.best_size.GetWidth() : pane.rect.GetWidth(),
                          horizontal ? pane.rect.GetHeight() : pane.best_size.GetHeight());
        }
        evt.Skip();
    });
}

void AuiMgr::set_docked_width(wxWindow* window, int width)
{
    wxAuiPaneInfo& pane = GetPane(window);
    if (!pane.IsOk())
        return;
    pane.BestSize(width, pane.best_size.GetHeight());
    // A dock keeps its size from layout to layout; one of size 0 takes its panes' best size at the next.
    for (std::size_t i = 0; i < m_docks.size(); ++i) {
        wxAuiDockInfo& dock = m_docks[i];
        if (dock.dock_direction == pane.dock_direction && dock.dock_layer == pane.dock_layer && dock.dock_row == pane.dock_row)
            dock.size = 0;
    }
    Update();
}

wxAuiPaneInfo AuiMgr::sidebar_pane_info()
{
    return wxAuiPaneInfo()
        .Name("sidebar")
        .Left()
        .CloseButton(false)
        .TopDockable(false)
        .BottomDockable(false)
        .BestSize(wxSize(39 * wxGetApp().em_unit(), 90 * wxGetApp().em_unit()));
}

wxAuiFloatingFrame* AuiMgr::CreateFloatingFrame(wxWindow* parent, const wxAuiPaneInfo& pane)
{
    auto* frame = new FloatFrame(parent, this, pane);
    // A pane kept from the automation (the Run Script panel) floats in a window kept from it too, which captures then
    // leave out as they leave out the person's own dialogs.
    if (pane.window != nullptr && pane.window->GetName() == Mcp::kHiddenFromAutomation)
        frame->SetName(Mcp::kHiddenFromAutomation);
    return frame;
}

}} // namespace Slic3r::GUI
