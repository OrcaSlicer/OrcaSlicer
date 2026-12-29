#pragma once

#include "StagedBuild.hpp"

#include <wx/defs.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>
#include <wx/string.h>

#include <string>

namespace Slic3r {
class MachineObject;

namespace GUI {

wxDECLARE_EVENT(EVT_CALIBRATION_JOB_FINISHED, wxCommandEvent);

// A page CalibrationPanel hosts for one registered PrinterCalibration. It supplies the host-facing
// identity, retirement state and lifecycle hooks. A step-based calibration derives CalibrationWizard
// from it; a calibration whose page has no steps can derive from it directly.
class HostedCalibrationPage : public wxPanel, public StagedBuild
{
public:
    HostedCalibrationPage(wxWindow* parent, wxWindowID id = wxID_ANY, const wxPoint& pos = wxDefaultPosition,
                          const wxSize& size = wxDefaultSize, long style = wxTAB_TRAVERSAL);
    ~HostedCalibrationPage() override = default;

    // Stable identifier assigned when this page is constructed. It lets an asynchronous calibration
    // job route completion and errors back to the page that started it, even if the panel's hosted
    // pages or tab selection change while the job is in flight.
    int job_target_id() const { return m_job_target_id; }

    // Marks the page detached from the panel. Retire state is a flag only, safe to set from
    // synchronous registry notifications. Only the job-completion dispatch in this base checks
    // is_retired() centrally; derived pages must check is_retired() in their own delayed handlers,
    // as the existing wizards do. Already-started uploads continue independently.
    void retire() { m_retired = true; }
    bool is_retired() const { return m_retired; }

    // Device and UI lifecycle hooks the host calls. A page overrides the ones it uses.
    virtual void update(MachineObject* obj) {}
    virtual void on_device_connected(MachineObject* obj) {}
    virtual void update_print_error_info(int code, std::string msg, std::string extra) {}
    virtual void on_cali_job_finished(wxString evt_data) {}
    virtual void msw_rescale() {}
    virtual void on_sys_color_changed() {}

    void on_cali_job_finished(wxCommandEvent& event);

protected:
    int  m_job_target_id{0};
    bool m_retired{false};
};

}} // namespace Slic3r::GUI
