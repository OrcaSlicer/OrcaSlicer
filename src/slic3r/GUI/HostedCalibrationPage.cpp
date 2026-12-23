#include "HostedCalibrationPage.hpp"

#include <wx/defs.h>
#include <wx/event.h>
#include <wx/gdicmn.h>
#include <wx/panel.h>

#include <atomic>

namespace Slic3r { namespace GUI {

wxDEFINE_EVENT(EVT_CALIBRATION_JOB_FINISHED, wxCommandEvent);

namespace {

int allocate_job_target_id()
{
    static std::atomic<int> next_id{ 1 };
    return next_id.fetch_add(1, std::memory_order_relaxed);
}

} // namespace

HostedCalibrationPage::HostedCalibrationPage(wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size,
                                             long style)
    : wxPanel(parent, id, pos, size, style)
    , m_job_target_id(allocate_job_target_id())
{
    Bind(EVT_CALIBRATION_JOB_FINISHED, &HostedCalibrationPage::on_cali_job_finished, this);
}

void HostedCalibrationPage::on_cali_job_finished(wxCommandEvent& event)
{
    if (is_retired()) {
        event.Skip();
        return;
    }
    on_cali_job_finished(event.GetString());
    event.Skip();
}

}} // namespace Slic3r::GUI
