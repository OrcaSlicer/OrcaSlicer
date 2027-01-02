#pragma once

#include <functional>

#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/string.h>

class wxBoxSizer;
class wxFrame;
class wxPanel;
class wxScrolledWindow;
class wxSizer;
class wxWindow;

namespace Slic3r::GUI {

// The player and its backend stay alive as the containing panel moves between windows.
class CameraView : public wxEvtHandler
{
public:
    CameraView(wxScrolledWindow& status, wxBoxSizer& columns, wxSizer& slot, wxPanel& player,
               std::function<wxFrame*()> create_frame, std::function<void(bool)> on_detach);
    ~CameraView() override;
    static wxFrame* create_frame(wxWindow* parent);
    bool theatre() const;
    void toggle_theatre();
    void toggle_pop_out(const wxString& title);
    bool detached() const;
    void set_title(const wxString& title);

private:
    void dock();
    void layout();
    void on_player_show(wxShowEvent& event);
    void on_size(wxSizeEvent& event);
    void on_close(wxCloseEvent& event);

    wxScrolledWindow& m_status;
    wxBoxSizer& m_columns;
    wxSizer& m_slot;
    wxPanel& m_player;
    std::function<wxFrame*()> m_create_frame;
    std::function<void(bool)> m_on_detach;
    wxFrame* m_frame = nullptr;
};

}
