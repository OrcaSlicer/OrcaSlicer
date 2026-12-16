#pragma once

#include <wx/button.h>
#include <wx/dialog.h>
#include <wx/event.h>
#include <wx/string.h>

#include <string>
#include "AMSTopology.hpp"

class wxStaticText;

namespace Slic3r { class MachineObject; }

namespace Slic3r { namespace GUI {

class AMSTopologyCanvas;

class AMSTopologyDialog : public wxDialog
{
public:
    AMSTopologyDialog(wxWindow* parent, MachineObject* printer);

    const std::string& selected_ams_id() const { return m_selected_ams_id; }
    const std::string& selected_slot_id() const { return m_selected_slot_id; }
    int selected_tool() const { return m_selected_tool; }

private:
    void on_canvas_selection(const std::string& ams_id, const std::string& slot_id, int tool, const wxString& summary);
    void on_show_in_panel(wxCommandEvent& event);

    AMSTopologyModel  m_model;
    AMSTopologyCanvas* m_canvas{nullptr};
    wxStaticText*      m_summary{nullptr};
    wxButton*          m_show_button{nullptr};
    std::string        m_selected_ams_id;
    std::string        m_selected_slot_id;
    int                m_selected_tool{-1};
};

}} // namespace Slic3r::GUI
