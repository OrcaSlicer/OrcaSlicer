#include "CameraView.hpp"

#include "GUI_Utils.hpp"

#include <algorithm>
#include <functional>
#include <utility>
#include <wx/defs.h>
#include <wx/event.h>
#include <wx/frame.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/scrolwin.h>
#include <wx/sizer.h>
#include <wx/string.h>
#include <wx/window.h>

namespace Slic3r::GUI {

namespace {
class CameraFrame final : public DPIFrame
{
public:
    explicit CameraFrame(wxWindow* parent) : DPIFrame(parent, wxID_ANY, wxEmptyString)
    {
        SetSizerAndFit(new wxBoxSizer(wxVERTICAL));
        on_dpi_changed(GetRect());
    }

private:
    void on_dpi_changed(const wxRect&) override { SetMinClientSize(FromDIP(wxSize(240, 135))); }
};
}

wxFrame* CameraView::create_frame(wxWindow* parent)
{
    return new CameraFrame(parent);
}

CameraView::CameraView(wxScrolledWindow& status, wxBoxSizer& columns, wxSizer& slot, wxPanel& player,
                       std::function<wxFrame*()> create_frame, std::function<void(bool)> on_detach)
    : m_status(status), m_columns(columns), m_slot(slot), m_player(player),
      m_create_frame(std::move(create_frame)), m_on_detach(std::move(on_detach))
{
    // The native player, web camera and playback bar can each change visibility
    // while the Status page and its layout are in a different window.
    for (wxWindow* child : m_player.GetChildren())
        child->Bind(wxEVT_SHOW, &CameraView::on_player_show, this);
    m_status.Bind(wxEVT_SIZE, &CameraView::on_size, this);
}

CameraView::~CameraView()
{
    dock();
}

bool CameraView::detached() const
{
    return m_frame != nullptr;
}

bool CameraView::theatre() const
{
    return m_columns.GetOrientation() == wxVERTICAL;
}

void CameraView::toggle_theatre()
{
    dock();
    m_columns.SetOrientation(theatre() ? wxHORIZONTAL : wxVERTICAL);
    layout();
    m_status.Scroll(0, 0);
}

void CameraView::layout()
{
    if (!detached()) {
        const wxSize viewport = m_status.GetClientSize();
        int height = m_status.FromDIP(328);
        if (theatre()) {
            int top;
            m_status.CalcUnscrolledPosition(0, m_player.GetPosition().y, nullptr, &top);
            height = std::clamp(viewport.y - top - m_status.FromDIP(48), 1,
                                std::max(1, viewport.x * 9 / 16 + m_status.FromDIP(40)));
        }
        m_player.SetMinSize({-1, height});
    }
    m_status.FitInside();
    m_status.Layout();
}

void CameraView::on_player_show(wxShowEvent& event)
{
    m_player.Layout();
    event.Skip();
}

void CameraView::on_size(wxSizeEvent& event)
{
    event.Skip();
    if (theatre() && !detached())
        layout();
}

void CameraView::set_title(const wxString& title)
{
    if (detached() && title != m_frame->GetTitle())
        m_frame->SetTitle(title);
}

void CameraView::toggle_pop_out(const wxString& title)
{
    if (detached()) {
        dock();
        return;
    }

    const wxSize initial_size = m_player.GetSize();
    m_frame = m_create_frame();
    m_frame->Bind(wxEVT_CLOSE_WINDOW, &CameraView::on_close, this);

    m_frame->SetTitle(title);
    m_frame->SetClientSize(initial_size);
    m_slot.Detach(&m_player);
    m_player.Reparent(m_frame);
    m_player.SetMinSize(wxDefaultSize);
    m_frame->GetSizer()->Add(&m_player, 1, wxEXPAND);
    m_frame->Layout();
    m_frame->CentreOnParent();
    m_frame->Show();
    m_on_detach(true);
    layout();
}

void CameraView::on_close(wxCloseEvent&)
{
    dock();
}

void CameraView::dock()
{
    if (!detached())
        return;

    m_frame->GetSizer()->Detach(&m_player);
    m_player.Reparent(&m_status);
    m_slot.Add(&m_player, 1, wxEXPAND);
    auto* frame = std::exchange(m_frame, nullptr);
    m_on_detach(false);
    frame->Destroy();
    // Reposition the player below the dashboard header before measuring the theatre viewport.
    if (theatre())
        m_status.Layout();
    layout();
}

}
