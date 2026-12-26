#ifndef slic3r_GUI_CalibrationWizardCaliPage_hpp_
#define slic3r_GUI_CalibrationWizardCaliPage_hpp_

#include "CalibrationWizardPage.hpp"
#include "StatusPanel.hpp"
#include "libslic3r/calib.hpp"
#include <wx/event.h>
#include <wx/gdicmn.h>
#include "slic3r/GUI/DeviceManager.hpp"
#include <wx/sizer.h>
#include "slic3r/GUI/ReleaseNote.hpp"
#include <vector>

class StepIndicator;
class Label;
class wxPanel;

namespace Slic3r { namespace GUI {

class CalibrationCaliPage : public CalibrationWizardPage
{
public:
    CalibrationCaliPage(wxWindow* parent,
        CalibMode cali_mode,
        CaliPageType cali_type = CaliPageType::CALI_PAGE_CALI,
        wxWindowID id = wxID_ANY,
        const wxPoint& pos = wxDefaultPosition,
        const wxSize& size = wxDefaultSize,
        long style = wxTAB_TRAVERSAL);
    ~CalibrationCaliPage();

    void create_page(wxWindow* parent);
    void on_subtask_pause_resume(wxCommandEvent& event);
    void on_subtask_abort(wxCommandEvent& event);
    void set_cali_img();
    void update(MachineObject* obj) override;
    void update_subtask(MachineObject* obj);
    // An auto Flow Dynamics run on a rack (H3C), sent by this wizard: the only run whose steps drive the progress.
    bool is_auto_rack_run(MachineObject* obj) const;
    int  get_progress_percent(int task_progress) const;
    void update_stage_list(MachineObject* obj);
    void update_hotend_list(MachineObject* obj);
    void update_basic_print_data(bool def, float weight = 0.0, int prediction = 0);
    void reset_printing_values();
    void clear_last_job_status();
    void set_pa_cali_image(int stage);

    void on_device_connected(MachineObject* obj) override;

    void set_cali_method(CalibrationMethod method) override;
    virtual bool Show(bool show = true) override;
    void msw_rescale() override;

protected:
    float get_selected_calibration_nozzle_dia(MachineObject* obj);

    bool                m_print_finish {false};
    bool                m_is_between_start_and_running { false };
    // the running job was sent by this wizard, so selected_cali_preset describes it
    bool                m_job_sent_here { false };
    wxBoxSizer*         m_top_sizer;
    CaliPageStepGuide*  m_step_panel { nullptr };
    PrintingTaskPanel*  m_printing_panel { nullptr };
    CaliPagePicture*    m_picture_panel;
    // the printer's planned steps for the running calibration: a count and a short window around the
    // current step (the last one done, the current one and the next two)
    wxPanel*            m_stage_panel { nullptr };
    Label*              m_hotend_list { nullptr };
    Label*              m_stage_count { nullptr };
    StepIndicator*      m_stage_flow { nullptr };
    std::vector<int>    m_last_stage_list;
    int                 m_stage_reached { -1 };
    int                 m_stage_window_first { -2 };
    SecondaryCheckDialog* abort_dlg { nullptr };
    int                 m_cur_extruder_id{0};
};

}} // namespace Slic3r::GUI

#endif