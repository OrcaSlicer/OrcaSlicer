#include "PrintOptionsDialog.hpp"
#include <boost/log/trivial.hpp>
#include <cstddef>
#include <ctime>
#include <cassert>
#include <initializer_list>
#include <wx/colour.h>
#include "slic3r/GUI/Widgets/StateColor.hpp"
#include <utility>
#include "slic3r/GUI/GUI_Utils.hpp"
#include <wx/wx.h>
#include <functional>
#include <wx/gdicmn.h>
#include <wx/toplevel.h>
#include <wx/scrolwin.h>
#include <wx/types.h>
#include <wx/tglbtn.h>
#include <wx/event.h>
#include <string>
#include <vector>
#include <wx/string.h>
#include "slic3r/GUI/DeviceCore/DevConfigUtil.h"
#include "slic3r/GUI/DeviceManager.hpp"
#include <wx/sizer.h>
#include "slic3r/GUI/Widgets/Button.hpp"
#include "libslic3r/CommonDefs.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include <wx/utils.h>
#include <wx/msgdlg.h>
#include "I18N.hpp"
#include "GUI_App.hpp"
#include "libslic3r/Utils.hpp"
#include "Widgets/SwitchButton.hpp"
#include "MsgDialog.hpp"

#include "DeviceCore/DevConfig.h"
#include "DeviceCore/DevExtruderSystem.h"
#include "DeviceCore/DevNozzleSystem.h"
#include "DeviceCore/DevFan.h"
#include "DeviceCore/DevPrintOptions.h"

static const wxColour STATIC_BOX_LINE_COL = wxColour(238, 238, 238);
static const wxColour STATIC_TEXT_CAPTION_COL = wxColour(54, 54, 54); // #363636
static const wxColour STATIC_TEXT_EXPLAIN_COL = wxColour(100, 100, 100);

#define PRINT_OPTIONS_WRAP_WIDTH FromDIP(410)

namespace Slic3r { namespace GUI {

static StateColor btn_bg_green(std::pair<wxColour, int>(wxColour(206, 206, 206), StateColor::Disabled),
                               std::pair<wxColour, int>(wxColour(0, 137, 123), StateColor::Pressed),
                               std::pair<wxColour, int>(wxColour(38, 166, 154), StateColor::Hovered),
                               std::pair<wxColour, int>(wxColour(0, 150, 136), StateColor::Normal));

PrintOptionsDialog::PrintOptionsDialog(wxWindow* parent)
    : DPIDialog(parent, wxID_ANY, _L("Print Options"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
{
    this->SetDoubleBuffered(true);
    SetBackgroundColour(*wxWHITE);
    // SetMinSize(FromDIP(wxSize{wxDefaultCoord,520}));


    m_scrollwindow = new wxScrolledWindow(this, wxID_ANY);
    m_scrollwindow->SetScrollRate(0, FromDIP(20));
    m_scrollwindow->SetBackgroundColour(*wxWHITE);
    m_scrollwindow->SetMinSize(wxSize(FromDIP(480), wxDefaultCoord));
    m_scrollwindow->SetMaxSize(wxSize(FromDIP(480), wxDefaultCoord));

    auto m_options_sizer = create_settings_group(m_scrollwindow);
    m_options_sizer->SetMinSize(wxSize(FromDIP(460), wxDefaultCoord));

    m_scrollwindow->SetSizer(m_options_sizer);

    wxBoxSizer *mainSizer = new wxBoxSizer(wxVERTICAL);
    mainSizer->Add(m_scrollwindow, 1, wxEXPAND);
    this->SetSizer(mainSizer);

    m_options_sizer->Fit(m_scrollwindow);
    m_scrollwindow->FitInside();

    this->Layout();
    mainSizer->SetMinSize(wxDefaultCoord, FromDIP(520));
    mainSizer->Fit(this);
    //this->Fit();

     m_cb_ai_monitoring->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &evt) {
        if (obj) {
            int         level = ai_monitoring_level_list->GetSelection();
            std::string lvl   = sensitivity_level_to_msg_string((AiMonitorSensitivityLevel) level);
            if (!lvl.empty())
                obj->command_xcam_control_ai_monitoring(m_cb_ai_monitoring->GetValue(), lvl);
            else
                BOOST_LOG_TRIVIAL(warning) << "print_option: lvl = " << lvl;
        }
        evt.Skip();
    });


      // refine printer function options
    m_cb_spaghetti_detection->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) {
            int         level = spaghetti_detection_level_list->GetSelection();
            std::string lvl   = sensitivity_level_to_msg_string((AiMonitorSensitivityLevel) level);
            if (!lvl.empty())
                obj->command_xcam_control_spaghetti_detection(m_cb_spaghetti_detection->GetValue(), lvl);
            else
                BOOST_LOG_TRIVIAL(warning) << "print_option: lvl = " << lvl;
        }
        evt.Skip();
    });


       m_cb_purgechutepileup_detection->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &evt) {
        if (obj) {
            int         level = purgechutepileup_detection_level_list->GetSelection();
            std::string lvl   = sensitivity_level_to_msg_string((AiMonitorSensitivityLevel) level);
            if (!lvl.empty())
                obj->command_xcam_control_purgechutepileup_detection(m_cb_purgechutepileup_detection->GetValue(), lvl);
            else
                BOOST_LOG_TRIVIAL(warning) << "print_option: lvl = " << lvl;
        }
        evt.Skip();
    });


       m_cb_nozzleclumping_detection->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &evt) {
           if (obj) {
               int         level = nozzleclumping_detection_level_list->GetSelection();
               std::string lvl   = sensitivity_level_to_msg_string((AiMonitorSensitivityLevel) level);
               if (!lvl.empty())
                   obj->command_xcam_control_nozzleclumping_detection(m_cb_nozzleclumping_detection->GetValue(), lvl);
               else
                   BOOST_LOG_TRIVIAL(warning) << "print_option: lvl = " << lvl;
           }
           evt.Skip();
       });

        m_cb_airprinting_detection->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent &evt) {
           if (obj) {
               int         level = airprinting_detection_level_list->GetSelection();
               std::string lvl   = sensitivity_level_to_msg_string((AiMonitorSensitivityLevel) level);
               if (!lvl.empty())
                   obj->command_xcam_control_airprinting_detection(m_cb_airprinting_detection->GetValue(), lvl);
               else
                   BOOST_LOG_TRIVIAL(warning) << "print_option: lvl = " << lvl;
           }
           evt.Skip();
       });



    m_cb_first_layer->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) {
            obj->command_xcam_control_first_layer_inspector(m_cb_first_layer->GetValue(), false);
        }
        evt.Skip();
    });

    m_cb_auto_recovery->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) {
            obj->command_xcam_control_auto_recovery_step_loss(m_cb_auto_recovery->GetValue());
        }
        evt.Skip();
    });

    m_cb_save_remote_print_file_to_storage->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt)
    {
        if (obj) { obj->command_set_save_remote_print_file_to_storage(m_cb_save_remote_print_file_to_storage->GetValue());}
        evt.Skip();
    });

    m_cb_plate_mark->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) {
            obj->command_xcam_control_buildplate_marker_detector(m_cb_plate_mark->GetValue());
        }
        evt.Skip();
    });
    m_cb_sup_sound->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) {
            obj->command_xcam_control_allow_prompt_sound(m_cb_sup_sound->GetValue());
        }
        evt.Skip();
    });
    m_cb_filament_tangle->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) {
            obj->command_xcam_control_filament_tangle_detect(m_cb_filament_tangle->GetValue());
        }
        evt.Skip();
    });
    m_cb_nozzle_blob->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) {
            obj->command_nozzle_blob_detect(m_cb_nozzle_blob->GetValue());
        }
        evt.Skip();
        });

    m_cb_open_door->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (m_cb_open_door->GetValue()) {
            if (obj) { obj->command_set_door_open_check(MachineObject::DOOR_OPEN_CHECK_ENABLE_WARNING); }
        } else {
            if (obj) { obj->command_set_door_open_check(MachineObject::DOOR_OPEN_CHECK_DISABLE); }
        }
        evt.Skip();
    });

    open_door_switch_board->Bind(wxCUSTOMEVT_SWITCH_POS, [this](wxCommandEvent& evt)
    {
        if (evt.GetInt() == 0)
        {
            if (obj) { obj->command_set_door_open_check(MachineObject::DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT); }
        }
        else if (evt.GetInt() == 1)
        {
            if (obj) { obj->command_set_door_open_check(MachineObject::DOOR_OPEN_CHECK_ENABLE_WARNING); }
        }
        evt.Skip();
    });

    // Firmware print-option toggles (each gated on a fun2 capability bit, published via DevPrintOptions).
    m_cb_plate_align->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) { obj->GetPrintOptions()->command_xcam_control_build_plate_align_detector(m_cb_plate_align->GetValue()); }
        evt.Skip();
    });

    m_cb_fod_check->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) { obj->GetPrintOptions()->command_xcam_control_fod_check(m_cb_fod_check->GetValue()); }
        evt.Skip();
    });

    m_cb_displacement_detection->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) { obj->GetPrintOptions()->command_xcam_control_displacement_detection(m_cb_displacement_detection->GetValue()); }
        evt.Skip();
    });

    m_cb_purify_air_at_print_end->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (obj) { obj->GetPrintOptions()->command_xcam_control_purify_air_at_print_end(m_cb_purify_air_at_print_end->GetValue()); }
        evt.Skip();
    });

    purify_air_switch_board->Bind(wxCUSTOMEVT_SWITCH_POS, [this](wxCommandEvent& evt) {
        if (evt.GetInt() == 0) {
            if (obj) { obj->GetPrintOptions()->command_xcam_control_purify_air_at_print_end((int) DevPrintOptions::PurifyAirAtPrintEndState::PurifyAirByOutside); }
        } else if (evt.GetInt() == 1) {
            if (obj) { obj->GetPrintOptions()->command_xcam_control_purify_air_at_print_end((int) DevPrintOptions::PurifyAirAtPrintEndState::PurifyAirByInside); }
        }
        evt.Skip();
    });

    m_smart_nozzle_blob_mode_switch->Bind(wxCUSTOMEVT_MULTISWITCH_SELECTION, [this](wxCommandEvent& evt) {
        if (!obj || !obj->GetPrintOptions()) { evt.Skip(); return; }
        int sel = m_smart_nozzle_blob_mode_switch->GetSelection();
        // UI: 0=Auto, 1=On, 2=Off -> protocol: 0=off, 1=on, 2=auto
        int mode_map[] = {2, 1, 0};
        if (sel < 0 || sel > 2) { evt.Skip(); return; }

        // If currently in Auto (current_detect_value == 2), a print is running, and a loaded
        // filament is stringing-prone, confirm before enabling — turning blob detection on
        // mid-print with such filament can degrade quality.
        const auto* blob_opt = obj->GetPrintOptions()->GetDetectionOption(PrintOptionEnum::Smart_Nozzle_Blob_Detection);
        const bool was_auto = blob_opt && blob_opt->current_detect_value == 2;
        if (sel == 1 /*On*/ && was_auto && obj->is_in_printing()
            && obj->any_loaded_filament_is_stringing_prone()) {
            wxString message = _L("There is stringing-prone filament in the current print job. "
                                  "Enabling nozzle clumping detection now may degrade print quality. "
                                  "Are you sure you want to enable it?");
            wxString caption = _L("Enable Nozzle Clumping Detection");
            // Themed warning dialog with Cancel as the highlighted default, so the safe choice (leave
            // detection off) is the default and Confirm must be actively picked.
            MessageDialog dialog(this, message, caption, wxICON_WARNING);
            dialog.AddButton(wxID_CANCEL, _L("Cancel"),  true);
            dialog.AddButton(wxID_OK,     _L("Confirm"), false);
            if (dialog.ShowModal() != wxID_OK) {
                // User cancelled: roll the switch back to Auto without sending the command.
                m_smart_nozzle_blob_mode_switch->SetSelection(0);
                update_smart_nozzle_blob_mode_desc(0);
                evt.Skip();
                return;
            }
        }

        obj->GetPrintOptions()->command_smart_nozzle_blob_detect_mode(mode_map[sel]);
        update_smart_nozzle_blob_mode_desc(sel);
        evt.Skip();
    });

    m_cb_snapshot_enable->Bind(wxEVT_TOGGLEBUTTON, [this](wxCommandEvent& evt) {
        if (!obj || !obj->GetPrintOptions()) { evt.Skip(); return; }
        if (m_cb_snapshot_enable->GetValue()) {
            wxString message = _L("When enabled, the printer will automatically capture photos of printed parts and upload them to the cloud. Would you like to enable this option?");
            wxString caption = _L("Confirm Enable Print Status Snapshot");
            wxMessageDialog dialog(this, message, caption, wxYES_NO | wxICON_QUESTION);
            dialog.SetYesNoLabels(_L("Confirm"), _L("Cancel"));
            if (dialog.ShowModal() == wxID_YES) {
                obj->GetPrintOptions()->command_snapshot_control(true);
                m_cb_snapshot_enable->SetValue(true);
            } else {
                m_cb_snapshot_enable->SetValue(false);
            }
        } else {
            obj->GetPrintOptions()->command_snapshot_control(false);
        }
        evt.Skip();
    });

    wxGetApp().UpdateDlgDarkUI(this);
}

PrintOptionsDialog::~PrintOptionsDialog()
{
    ai_monitoring_level_list->Disconnect(wxEVT_COMBOBOX, wxCommandEventHandler(PrintOptionsDialog::set_ai_monitor_sensitivity), NULL, this);
    // refine printer function options
    spaghetti_detection_level_list->Disconnect(wxEVT_COMBOBOX, wxCommandEventHandler(PrintOptionsDialog::set_spaghetti_detection_sensitivity), NULL, this);
    purgechutepileup_detection_level_list->Disconnect(wxEVT_COMBOBOX, wxCommandEventHandler(PrintOptionsDialog::set_purgechutepileup_detection_sensitivity), NULL, this);
    nozzleclumping_detection_level_list->Disconnect(wxEVT_COMBOBOX, wxCommandEventHandler(PrintOptionsDialog::set_nozzleclumping_detection_sensitivity), NULL, this);
    airprinting_detection_level_list->Disconnect(wxEVT_COMBOBOX, wxCommandEventHandler(PrintOptionsDialog::set_airprinting_detection_sensitivity), NULL, this);
}

void PrintOptionsDialog::on_dpi_changed(const wxRect& suggested_rect)
{
    std::function<void(wxWindow*, int)> WalkControls;
    WalkControls = [&](wxWindow* parent, int depth) -> void {
        if (!parent) return;

        for (auto* child : parent->GetChildren()) {
            if (!child)
                continue;
            else if (auto* lcb = dynamic_cast<LabeledCheckBox*>(child))
                lcb->Rescale();
            else if (auto* cmb = dynamic_cast<ComboBox*>(child))
                cmb->Rescale();
            WalkControls(child, depth + 1);
        }
    };
    WalkControls(this, 0);

    m_scrollwindow->SetMinSize(wxSize(FromDIP(480), wxDefaultCoord));
    m_scrollwindow->SetMaxSize(wxSize(FromDIP(480), wxDefaultCoord));
    m_scrollwindow->GetSizer()->SetMinSize(wxSize(FromDIP(460), wxDefaultCoord));
    m_scrollwindow->FitInside();

    this->Layout();
    GetSizer()->SetMinSize(wxDefaultCoord, FromDIP(520));
    Fit();
}

void PrintOptionsDialog::update_ai_monitor_status()
{
    if (m_cb_ai_monitoring->GetValue()) {
        ai_monitoring_level_list->Enable();
    } else {
        ai_monitoring_level_list->Disable();
    }
}

// refine printer function options

void PrintOptionsDialog::update_spaghetti_detection_status()
{
    if (m_cb_spaghetti_detection->GetValue()) {
        spaghetti_detection_level_list->Enable();
    } else {
        spaghetti_detection_level_list->Disable();
    }
}

void PrintOptionsDialog::update_purgechutepileup_detection_status()
{
    if (m_cb_purgechutepileup_detection->GetValue()) {
        purgechutepileup_detection_level_list->Enable();
    } else {
        purgechutepileup_detection_level_list->Disable();
    }
}

void PrintOptionsDialog::update_nozzleclumping_detection_status()
{
    if (m_cb_nozzleclumping_detection->GetValue()) {
        nozzleclumping_detection_level_list->Enable();
    } else {
        nozzleclumping_detection_level_list->Disable();
    }
}

void PrintOptionsDialog::update_airprinting_detection_status()
{
    if (m_cb_airprinting_detection->GetValue()) {
        airprinting_detection_level_list->Enable();
    } else {
        airprinting_detection_level_list->Disable();
    }
}


// Whether the dialog has anything to show for `obj`: the conditions update_options() and its helpers
// apply to each switch, so a printer that has only a buzzer, a tangle sensor, a print cache, clumping
// detection or air purification still reaches its switch. Keep it in step with them.
bool PrintOptionsDialog::has_options(MachineObject* obj)
{
    if (!obj)
        return false;

    DevConfig*       config              = obj->GetConfig();
    DevPrintOptions* print_opts          = obj->GetPrintOptions();
    auto             detection_supported = [print_opts](PrintOptionEnum option) {
        const auto* opt = print_opts ? print_opts->GetDetectionOption(option) : nullptr;
        return opt && opt->is_support_detect;
    };
    const bool supports_safety = DevPrinterConfigUtil::support_safety_options(obj->printer_type);

    return (config && config->SupportAIMonitor() && !obj->xcam_disable_ai_detection_display) ||
           obj->is_support_spaghetti_detection || obj->is_support_purgechutepileup_detection ||
           obj->is_support_nozzleclumping_detection || obj->is_support_airprinting_detection ||
           obj->is_support_build_plate_marker_detect || (config && config->SupportFirstLayerInspect()) ||
           obj->is_support_auto_recovery_step_loss || obj->is_support_prompt_sound ||
           obj->is_support_filament_tangle_detect || (obj->is_opcp() && obj->is_support_nozzle_blob_detection) ||
           detection_supported(PrintOptionEnum::Buildplate_Align_Detection) ||
           detection_supported(PrintOptionEnum::FOD_Check_Detection) ||
           detection_supported(PrintOptionEnum::Displacement_Detection) ||
           (detection_supported(PrintOptionEnum::Smart_Nozzle_Blob_Detection) && !obj->is_opcp()) ||
           detection_supported(PrintOptionEnum::Snapshot_Detection) ||
           detection_supported(PrintOptionEnum::Purify_Air_At_Print_End) ||
           (config && config->SupportSaveRemotePrintFileToStorage()) ||
           (obj->support_door_open_check() && !supports_safety);
}

void PrintOptionsDialog::update_options(MachineObject* obj_)
{
    if (!obj_) return;

    if (obj_->is_support_spaghetti_detection || obj_->is_support_purgechutepileup_detection || obj_->is_support_nozzleclumping_detection || obj_->is_support_airprinting_detection) {
        ai_refine_panel->Show();
        text_ai_detections->Show();
        text_ai_detections_caption->Show();
    } else {
        ai_refine_panel->Hide();
        text_ai_detections->Hide();
        text_ai_detections_caption->Hide();
    }

    if (obj_->GetConfig()->SupportAIMonitor() && !obj_->xcam_disable_ai_detection_display) {
        m_ai_monitoring_sizer->Show(true);
    } else {
        m_ai_monitoring_sizer->Show(false);
    }

   //refine printer function options
    if (obj_->is_support_spaghetti_detection) {
        m_spaghetti_detection_sizer->Show(true);
    } else {
        m_spaghetti_detection_sizer->Show(false);
    }


    if (obj_->is_support_purgechutepileup_detection) {
        m_purgechutepileup_detection_sizer->Show(true);
    } else {
        m_purgechutepileup_detection_sizer->Show(false);
    }


    if (obj_->is_support_nozzleclumping_detection) {
        m_nozzleclumping_detection_sizer->Show(true);
    } else {
        m_nozzleclumping_detection_sizer->Show(false);
    }

    if (obj_->is_support_airprinting_detection) {
        m_airprinting_detection_sizer->Show(true);
    } else {
        m_airprinting_detection_sizer->Show(false);
    }



    if (obj_->is_support_build_plate_marker_detect) {
        if (obj_->m_plate_maker_detect_type == MachineObject::POS_CHECK && (m_cb_plate_mark->GetLabel() != _L("Enable detection of build plate position"))) {
            m_cb_plate_mark->SetLabel(_L("Enable detection of build plate position"));
            text_plate_mark_caption->SetLabel(_L("The localization tag of the build plate will be detected, and printing will be paused if the tag is not in predefined range."));
            text_plate_mark_caption->Wrap(PRINT_OPTIONS_WRAP_WIDTH);
        } else if (obj_->m_plate_maker_detect_type == MachineObject::TYPE_POS_CHECK && (m_cb_plate_mark->GetLabel() != _L("Build Plate Detection"))) {
            m_cb_plate_mark->SetLabel(_L("Build Plate Detection"));
            text_plate_mark_caption->SetLabel(_L("Identifies the type and position of the build plate on the heatbed. Pausing printing if a mismatch is detected."));
            text_plate_mark_caption->Wrap(PRINT_OPTIONS_WRAP_WIDTH);
        }

        m_plate_mark_sizer->Show(true);
    }
    else {
        m_plate_mark_sizer->Show(false);
    }

    if (obj_->GetConfig()->SupportFirstLayerInspect()) {
        m_first_layer_sizer->Show(true);
    }
    else {
        m_first_layer_sizer->Show(false);
    }

    if (obj_->is_support_auto_recovery_step_loss) {
        m_auto_recovery_sizer->Show(true);
    }
    else {
        m_auto_recovery_sizer->Show(false);
    }
    if (obj_->is_support_prompt_sound) {
        m_sup_sound_sizer->Show(true);
    }
    else {
        m_sup_sound_sizer->Show(false);
    }
    if (obj_->is_support_filament_tangle_detect) {
        m_filament_tangle_sizer->Show(true);
    }
    else {
        m_filament_tangle_sizer->Show(false);
    }
    // Only an OPCP printer shows the plain clumping switch, as its manifest's support_nozzle_blob_detect says; a
    // Bambu printer's stays hidden.
    if (obj_->is_opcp() && obj_->is_support_nozzle_blob_detection) {
        m_nozzle_blob_sizer->Show(true);
    }
    else {
        m_nozzle_blob_sizer->Show(false);
    }

    // Orca: firmware print-option toggles, each shown only when its fun2 capability bit is
    //       reported. A printer reporting none of these bits renders the dialog as before.
    auto* print_opts = obj_->GetPrintOptions();

    auto* plate_align_opt = print_opts ? print_opts->GetDetectionOption(PrintOptionEnum::Buildplate_Align_Detection) : nullptr;
    m_plate_align_sizer->Show(plate_align_opt && plate_align_opt->is_support_detect);

    auto* fod_opt = print_opts ? print_opts->GetDetectionOption(PrintOptionEnum::FOD_Check_Detection) : nullptr;
    m_fod_check_sizer->Show(fod_opt && fod_opt->is_support_detect);

    auto* displacement_opt = print_opts ? print_opts->GetDetectionOption(PrintOptionEnum::Displacement_Detection) : nullptr;
    m_displacement_detection_sizer->Show(displacement_opt && displacement_opt->is_support_detect);

    auto* smart_blob_opt = print_opts ? print_opts->GetDetectionOption(PrintOptionEnum::Smart_Nozzle_Blob_Detection) : nullptr;
    // OPCP has no smart clumping mode.
    m_smartnozzle_sizer->Show(smart_blob_opt && smart_blob_opt->is_support_detect && !obj_->is_opcp());

    UpdateOptionSavePrintFileToStorage(obj_);
    UpdateOptionOpenDoorCheck(obj_);
    UpdateOptionSnapshot(obj_);

    this->Freeze();

    if (plate_align_opt)   m_cb_plate_align->SetValue(plate_align_opt->current_detect_value == 1);
    if (fod_opt)           m_cb_fod_check->SetValue(fod_opt->current_detect_value == 1);
    if (displacement_opt)  m_cb_displacement_detection->SetValue(displacement_opt->current_detect_value == 1);
    if (smart_blob_opt && smart_blob_opt->is_support_detect && !obj_->is_opcp()) {
        // Protocol: 0=off, 1=on, 2=auto -> UI: 0=Auto, 1=On, 2=Off
        int mode   = smart_blob_opt->current_detect_value;
        int ui_map[] = {2, 1, 0};
        int ui_sel = (mode >= 0 && mode <= 2) ? ui_map[mode] : 0;
        m_smart_nozzle_blob_mode_switch->SetSelection(ui_sel);
        update_smart_nozzle_blob_mode_desc(ui_sel);
    }

    m_cb_first_layer->SetValue(obj_->xcam_first_layer_inspector);
    m_cb_plate_mark->SetValue(obj_->xcam_buildplate_marker_detector);
    m_cb_auto_recovery->SetValue(obj_->xcam_auto_recovery_step_loss);
    m_cb_sup_sound->SetValue(obj_->xcam_allow_prompt_sound);
    m_cb_filament_tangle->SetValue(obj_->xcam_filament_tangle_detect);
    m_cb_nozzle_blob->SetValue(obj_->nozzle_blob_detection_enabled);


    m_cb_ai_monitoring->SetValue(obj_->xcam_ai_monitoring);
    for (auto i = AiMonitorSensitivityLevel::LOW; i < LEVELS_NUM; i = (AiMonitorSensitivityLevel) (i + 1)) {
        if (sensitivity_level_to_msg_string(i) == obj_->xcam_ai_monitoring_sensitivity) {
            ai_monitoring_level_list->SetSelection((int) i);
            break;
        }
    }
    //refine printer function options
    m_cb_spaghetti_detection->SetValue(obj_->xcam_spaghetti_detection);
    for (auto i = AiMonitorSensitivityLevel::LOW; i < LEVELS_NUM; i = (AiMonitorSensitivityLevel) (i + 1)) {
        if (sensitivity_level_to_msg_string(i) == obj_->xcam_spaghetti_detection_sensitivity) {
            spaghetti_detection_level_list->SetSelection((int) i);
            break;
        }
    }

    m_cb_purgechutepileup_detection->SetValue(obj_->xcam_purgechutepileup_detection);
    for (auto i = AiMonitorSensitivityLevel::LOW; i < LEVELS_NUM; i = (AiMonitorSensitivityLevel) (i + 1)) {
         if (sensitivity_level_to_msg_string(i) == obj_->xcam_purgechutepileup_detection_sensitivity) {
            purgechutepileup_detection_level_list->SetSelection((int) i);
            break;
        }
    }

    m_cb_nozzleclumping_detection->SetValue(obj_->xcam_nozzleclumping_detection);
    for (auto i = AiMonitorSensitivityLevel::LOW; i < LEVELS_NUM; i = (AiMonitorSensitivityLevel) (i + 1)) {
        if (sensitivity_level_to_msg_string(i) == obj_->xcam_nozzleclumping_detection_sensitivity) {
            nozzleclumping_detection_level_list->SetSelection((int) i);
            break;
        }
    }


    m_cb_airprinting_detection->SetValue(obj_->xcam_airprinting_detection);
    for (auto i = AiMonitorSensitivityLevel::LOW; i < LEVELS_NUM; i = (AiMonitorSensitivityLevel) (i + 1)) {
        if (sensitivity_level_to_msg_string(i) == obj_->xcam_airprinting_detection_sensitivity) {
            airprinting_detection_level_list->SetSelection((int) i);
            break;
        }
    }

    update_ai_monitor_status();
    // refine printer function options
    update_spaghetti_detection_status();
    update_purgechutepileup_detection_status();
    update_nozzleclumping_detection_status();
    update_airprinting_detection_status();
    update_purify_air_at_print_end(obj_);


    this->Thaw();
    Layout();
}



void PrintOptionsDialog::UpdateOptionSavePrintFileToStorage(MachineObject *obj)
{
    if (obj && obj->GetConfig()->SupportSaveRemotePrintFileToStorage())
    {
        m_cb_save_remote_print_file_to_storage->SetValue(obj->get_save_remote_print_file_to_storage());
    }
    else
    {
        m_save_remote_print_file_sizer->Show(false);
    }
}

void PrintOptionsDialog::UpdateOptionOpenDoorCheck(MachineObject *obj)
{
    if (!obj || !obj->support_door_open_check()) {
        m_opendoor_sizer->Show(false);
        return;
    }

    // Determine if current printer supports safety options
    std::string current_printer_type = obj->printer_type;
    bool supports_safety = DevPrinterConfigUtil::support_safety_options(current_printer_type);

    // Hide door open check for printers that support safety options
    if (supports_safety) {
        m_opendoor_sizer->Show(false);
        return;
    }

    if (obj->get_door_open_check_state() != MachineObject::DOOR_OPEN_CHECK_DISABLE) {
        m_cb_open_door->SetValue(true);
        open_door_switch_board->Enable();

        if (obj->get_door_open_check_state() == MachineObject::DOOR_OPEN_CHECK_ENABLE_WARNING) {
            open_door_switch_board->updateState("left");
            open_door_switch_board->Refresh();
        } else if (obj->get_door_open_check_state() == MachineObject::DOOR_OPEN_CHECK_ENABLE_PAUSE_PRINT) {
            open_door_switch_board->updateState("right");
            open_door_switch_board->Refresh();
        }

    } else {
        m_cb_open_door->SetValue(false);
        open_door_switch_board->Disable();
    }

    m_opendoor_sizer->Show(true);
}

void PrintOptionsDialog::update_purify_air_at_print_end(MachineObject *obj_)
{
    if (!obj_ || !obj_->GetPrintOptions()) return;

    auto* opt = obj_->GetPrintOptions()->GetDetectionOption(PrintOptionEnum::Purify_Air_At_Print_End);
    if (!opt || !opt->is_support_detect) {
        purify_air_switch_board->Disable();
        m_purify_air_at_print_end_sizer->Show(false);
        return;
    }

    m_purify_air_at_print_end_sizer->Show(true);
    m_cb_purify_air_at_print_end->Enable();
    purify_air_switch_board->Enable();

    // Orca: this codebase's AirDuctData has no IsExaustFanExit() helper, so the exhaust/chamber
    //       fan is detected inline by scanning the air-duct parts for the chamber-fan id. An OPCP
    //       printer says instead whether it can exhaust the air outside (support_air_purification 2).
    bool has_exhaust_fan = obj_->is_opcp() && obj_->opcp_air_purification >= 2;
    if (!obj_->is_opcp())
        for (const auto& part : obj_->GetFan()->GetAirDuctData().parts) {
            if (part.id == int(AIR_FUN::FAN_CHAMBER_0_IDX)) { has_exhaust_fan = true; break; }
        }

    if (has_exhaust_fan) {
        text_purify_air_context->SetLabel(_L("Purifies the chamber air as the print finishes, based on the selected mode."));
        purify_air_switch_board->Show();
        if (opt->current_detect_value != 0) {
            m_cb_purify_air_at_print_end->SetValue(true);
            purify_air_switch_board->updateState(opt->current_detect_value == 1 ? "left" : "right");
            purify_air_switch_board->Refresh();
        } else {
            purify_air_switch_board->Disable();
            m_cb_purify_air_at_print_end->SetValue(false);
        }
    } else {
        text_purify_air_context->SetLabel(_L("Purifies the chamber air through internal circulation as each print finishes."));
        purify_air_switch_board->Hide();
        m_cb_purify_air_at_print_end->SetValue(opt->current_detect_value != 0);
    }
    text_purify_air_context->Wrap(PRINT_OPTIONS_WRAP_WIDTH);

    // Orca: disabled while a print is running (matches the reference); the reference's
    //       "unavailable during the task" toast is not ported.
    if (obj_->is_in_printing()) {
        m_cb_purify_air_at_print_end->Disable();
        purify_air_switch_board->Disable();
    }
}

void PrintOptionsDialog::update_smart_nozzle_blob_mode_desc(int selection)
{
    wxString desc;
    switch (selection) {
    case 0: // Auto
        desc = _L("Automatically match the corresponding switch strategy for leak-prone filaments (disable blob detection) and regular filaments (enable blob detection).");
        break;
    case 1: // On
        desc = _L("Detect whether the nozzle is wrapped by filament or other foreign matter.");
        break;
    case 2: // Off
        desc = _L("After disabling, nozzle wrapping cannot be detected, which may lead to print failure or nozzle damage.");
        break;
    default:
        desc = _L("Detect whether the nozzle is wrapped by filament or other foreign matter.");
        break;
    }
    text_smart_nozzle_blob_mode_desc->SetLabel(desc);
    text_smart_nozzle_blob_mode_desc->Wrap(FromDIP(400));
}

void PrintOptionsDialog::UpdateOptionSnapshot(MachineObject *obj)
{
    auto* opt = (obj && obj->GetPrintOptions()) ? obj->GetPrintOptions()->GetDetectionOption(PrintOptionEnum::Snapshot_Detection) : nullptr;
    const bool supported = opt && opt->is_support_detect;
    if (m_snapshot_sizer->IsShown(m_cb_snapshot_enable) != supported) {
        m_snapshot_sizer->Show(supported);
        Layout();
    }
    // The value follows the printer only while the dialog is on screen.
    if (!supported || !IsShown())
        return;

    if (time(nullptr) - opt->detect_hold_start > HOLD_TIME_6SEC) {
        m_cb_snapshot_enable->SetValue(opt->current_detect_value == 2);
    }
}

wxBoxSizer* PrintOptionsDialog::create_settings_group(wxWindow* parent)
{
    wxBoxSizer* sizer = new wxBoxSizer(wxVERTICAL);
    wxBoxSizer* line_sizer = new wxBoxSizer(wxHORIZONTAL);

  /*  auto m_line = new wxPanel(this, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxTAB_TRAVERSAL);
    m_line->SetBackgroundColour(wxColour(166, 169, 170));
    sizer->Add(m_line, 0, wxEXPAND, 0);*/

    //wxPanel *m_line = new wxPanel(parent, wxID_ANY, wxDefaultPosition, wxSize(-1, FromDIP(1)), wxTAB_TRAVERSAL);
    //m_line->SetBackgroundColour(wxColour(166, 169, 170));
    //sizer->Add(m_line, 0, wxEXPAND | wxLEFT | wxRIGHT, FromDIP(0));

    ai_refine_panel             = new wxPanel(parent);
    wxBoxSizer *ai_refine_sizer = new wxBoxSizer(wxVERTICAL);
    ai_refine_panel->SetBackgroundColour(*wxWHITE);

    const int caption_left = 24;
    const int v_spacing    = 18;

    auto add_checkbox = [](wxWindow* ctrl_parent, wxBoxSizer* sizer, const wxString& label){
        auto cb = new LabeledCheckBox(ctrl_parent, label);
        cb->SetFont(Label::Head_14);
        sizer->Add(cb, 0, wxEXPAND | wxBOTTOM, ctrl_parent->FromDIP(5));
        return cb;
    };

    auto add_caption = [this](wxWindow* ctrl_parent, wxBoxSizer* sizer, const wxString& label){
        auto lbl = new Label(ctrl_parent, label);
        lbl->SetFont(Label::Body_13);
        lbl->SetForegroundColour(STATIC_TEXT_CAPTION_COL);
        lbl->Wrap(PRINT_OPTIONS_WRAP_WIDTH);
        sizer->Add(lbl, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, ctrl_parent->FromDIP(caption_left));
        return lbl;
    };

    auto add_separator = [](wxWindow* ctrl_parent, wxBoxSizer* sizer, bool before_spacing){
        auto sep = new wxPanel(ctrl_parent, wxID_ANY, wxDefaultPosition, wxSize(-1, ctrl_parent->FromDIP(1)));
        sep->SetBackgroundColour(wxColour("#EEEEEE"));
        sizer->Add(sep, 0, wxEXPAND | (before_spacing ? (wxBOTTOM | wxTOP ) : wxBOTTOM), ctrl_parent->FromDIP(v_spacing));
        return sep;
    };

    auto add_sensitivity_combo = [this](wxWindow* ctrl_parent){
        auto combo = new ComboBox(ctrl_parent, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(ctrl_parent->FromDIP(100), -1), 0, NULL, wxCB_READONLY);
        for (auto i = AiMonitorSensitivityLevel::LOW; i < LEVELS_NUM; i = (AiMonitorSensitivityLevel) (i + 1)) {
            wxString level_option = sensitivity_level_to_label_string(i);
            combo->Append(level_option);
        }
        if (combo->GetCount() > 0)
            combo->SetSelection(0);
        return combo;
    };

    sizer->AddSpacer(FromDIP(15));

    // ai detections
    m_ai_detections_sizer = new wxBoxSizer(wxVERTICAL);
    text_ai_detections = new Label(ai_refine_panel, _L("AI Detections"));
    text_ai_detections->SetFont(Label::Head_14);
    m_ai_detections_sizer->Add(text_ai_detections, 0, wxEXPAND | wxBOTTOM, FromDIP(5));

    text_ai_detections_caption = new Label(ai_refine_panel, _L("Printer will send assistant message or pause printing if any of the following problem is detected."));
    text_ai_detections_caption->SetFont(Label::Body_13);
    text_ai_detections_caption->SetForegroundColour(STATIC_TEXT_CAPTION_COL);
    text_ai_detections_caption->Wrap(FromDIP(420));
    m_ai_detections_sizer->Add(text_ai_detections_caption, 0, wxEXPAND);

    ai_refine_sizer->Add(m_ai_detections_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));


     // ai monitoring with levels
    m_ai_monitoring_sizer = new wxBoxSizer(wxVERTICAL);
    m_cb_ai_monitoring    = add_checkbox(parent, m_ai_monitoring_sizer, _L("Enable AI monitoring of printing"));

    line_sizer                 = new wxBoxSizer(wxHORIZONTAL);
    text_ai_monitoring_caption = add_caption(parent, line_sizer, _L("Pausing Sensitivity:"));
    ai_monitoring_level_list   = add_sensitivity_combo(parent);
    line_sizer->Add(ai_monitoring_level_list, 0, wxEXPAND | wxLEFT, FromDIP(5));
    m_ai_monitoring_sizer->Add(line_sizer, 0, wxEXPAND | wxTOP, FromDIP(5));

    sizer->Add(m_ai_monitoring_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));


    //spaghetti detection  with levels
    m_spaghetti_detection_sizer       = new wxBoxSizer(wxVERTICAL);
    m_cb_spaghetti_detection          = add_checkbox(ai_refine_panel, m_spaghetti_detection_sizer, _L("Spaghetti Detection"));
    text_spaghetti_detection_caption0 = add_caption(ai_refine_panel, m_spaghetti_detection_sizer, _L("Detect spaghetti failures (scattered lose filament)."));

    line_sizer                        = new wxBoxSizer(wxHORIZONTAL);
    text_spaghetti_detection_caption1 = add_caption(ai_refine_panel, line_sizer, _L("Pausing Sensitivity:"));
    spaghetti_detection_level_list    = add_sensitivity_combo(ai_refine_panel);
    line_sizer->Add(spaghetti_detection_level_list, 0, wxEXPAND | wxLEFT, FromDIP(5));
    m_spaghetti_detection_sizer->Add(line_sizer, 0, wxEXPAND | wxTOP, FromDIP(5));

    ai_refine_sizer->Add(m_spaghetti_detection_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));


    //purge chute pile-up detection
    m_purgechutepileup_detection_sizer       = new wxBoxSizer(wxVERTICAL);
    m_cb_purgechutepileup_detection          = add_checkbox(ai_refine_panel, m_purgechutepileup_detection_sizer, _L("Purge Chute Pile-Up Detection"));
    text_purgechutepileup_detection_caption0 = add_caption(ai_refine_panel, m_purgechutepileup_detection_sizer, _L("Monitor if the waste is piled up in the purge chute."));

    line_sizer                               = new wxBoxSizer(wxHORIZONTAL);
    text_purgechutepileup_detection_caption1 = add_caption(ai_refine_panel, line_sizer, _L("Pausing Sensitivity:"));
    purgechutepileup_detection_level_list    = add_sensitivity_combo(ai_refine_panel);
    line_sizer->Add(purgechutepileup_detection_level_list, 0, wxEXPAND | wxLEFT, FromDIP(5));
    m_purgechutepileup_detection_sizer->Add(line_sizer, 0, wxEXPAND | wxTOP, FromDIP(5));

    ai_refine_sizer->Add(m_purgechutepileup_detection_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));


    //nozzle clumping detection
    m_nozzleclumping_detection_sizer       = new wxBoxSizer(wxVERTICAL);
    m_cb_nozzleclumping_detection          = add_checkbox(ai_refine_panel, m_nozzleclumping_detection_sizer, _L("Nozzle Clumping Detection"));
    text_nozzleclumping_detection_caption0 = add_caption(ai_refine_panel, m_nozzleclumping_detection_sizer, _L("Check if the nozzle is clumping by filaments or other foreign objects."));

    line_sizer                             = new wxBoxSizer(wxHORIZONTAL);
    text_nozzleclumping_detection_caption1 = add_caption(ai_refine_panel, line_sizer, _L("Pausing Sensitivity:"));
    nozzleclumping_detection_level_list    = add_sensitivity_combo(ai_refine_panel);
    line_sizer->Add(nozzleclumping_detection_level_list, 0, wxEXPAND | wxLEFT, FromDIP(5));
    m_nozzleclumping_detection_sizer->Add(line_sizer, 0, wxEXPAND | wxTOP, FromDIP(5));

    ai_refine_sizer->Add(m_nozzleclumping_detection_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));

    //air printing detection
    m_airprinting_detection_sizer       = new wxBoxSizer(wxVERTICAL);
    m_cb_airprinting_detection          = add_checkbox(ai_refine_panel, m_airprinting_detection_sizer, _L("Air Printing Detection"));
    text_airprinting_detection_caption0 = add_caption(ai_refine_panel, m_airprinting_detection_sizer, _L("Detects air printing caused by nozzle clogging or filament grinding."));

    line_sizer                          = new wxBoxSizer(wxHORIZONTAL);
    text_airprinting_detection_caption1 = add_caption(ai_refine_panel, line_sizer, _L("Pausing Sensitivity:"));
    airprinting_detection_level_list    = add_sensitivity_combo(ai_refine_panel);
    line_sizer->Add(airprinting_detection_level_list, 0, wxEXPAND | wxLEFT, FromDIP(5));
    m_airprinting_detection_sizer->Add(line_sizer, 0, wxEXPAND);

    ai_refine_sizer->Add(m_airprinting_detection_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));

    ai_refine_panel->SetSizer(ai_refine_sizer);
    sizer->Add(ai_refine_panel, 0, wxEXPAND);

    add_separator(ai_refine_panel, ai_refine_sizer, false);

    // detection of build plate position
    m_plate_mark_sizer      = new wxBoxSizer(wxVERTICAL);
    m_cb_plate_mark         = add_checkbox(parent, m_plate_mark_sizer, _L("Enable detection of build plate position"));
    text_plate_mark_caption = add_caption(parent, m_plate_mark_sizer, _L("The localization tag of the build plate will be detected, and printing will be paused if the tag is not in predefined range."));
    add_separator(parent, m_plate_mark_sizer, true);
    sizer->Add(m_plate_mark_sizer, 0, wxEXPAND);
    m_plate_mark_sizer->Show(false);

    // detection of first layer
    m_first_layer_sizer = new wxBoxSizer(wxVERTICAL);
    m_cb_first_layer    = add_checkbox(parent, m_first_layer_sizer, _L("First Layer Inspection"));
    add_separator(parent, m_first_layer_sizer, true);
    sizer->Add(m_first_layer_sizer, 0, wxEXPAND);
    m_first_layer_sizer->Show(false);

    // auto-recovery from step loss
    m_auto_recovery_sizer = new wxBoxSizer(wxVERTICAL);
    m_cb_auto_recovery    = add_checkbox(parent, m_auto_recovery_sizer, _L("Auto-recover from step loss"));
    add_separator(parent, m_auto_recovery_sizer, true);
    sizer->Add(m_auto_recovery_sizer, 0, wxEXPAND);
    m_auto_recovery_sizer->Show(false);

     //Save remote file to local storage
    m_save_remote_print_file_sizer                 = new wxBoxSizer(wxVERTICAL);
    m_cb_save_remote_print_file_to_storage         = add_checkbox(parent, m_save_remote_print_file_sizer, _L("Store Sent Files on External Storage"));
    text_save_remote_print_file_to_storage_explain = add_caption(parent, m_save_remote_print_file_sizer, _L("Save the printing files sent from the slicer and other apps on External Storage")); // Orca: neutral wording (vendor app names removed)
    sizer->Add(m_save_remote_print_file_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));

    //Allow prompt sound
    m_sup_sound_sizer = new wxBoxSizer(wxVERTICAL);
    m_cb_sup_sound    = add_checkbox(parent, m_sup_sound_sizer, _L("Allow Prompt Sound"));
    add_separator(parent, m_sup_sound_sizer, true);
    sizer->Add(m_sup_sound_sizer, 0, wxEXPAND);
    m_sup_sound_sizer->Show(false);

    //filament tangle detect
    m_filament_tangle_sizer = new wxBoxSizer(wxVERTICAL);
    m_cb_filament_tangle    = add_checkbox(parent, m_filament_tangle_sizer, _L("Filament Tangle Detection"));
    add_separator(parent, m_filament_tangle_sizer, true);
    sizer->Add(m_filament_tangle_sizer, 0, wxEXPAND);
    m_filament_tangle_sizer->Show(false);

    //nozzle blob detect
    m_nozzle_blob_sizer      = new wxBoxSizer(wxVERTICAL);
    m_cb_nozzle_blob         = add_checkbox(parent, m_nozzle_blob_sizer, _L("Nozzle Clumping Detection"));
    text_nozzle_blob_caption = add_caption(parent, m_nozzle_blob_sizer, _L("Check if the nozzle is clumping by filament or other foreign objects."));
    add_separator(parent, m_nozzle_blob_sizer, true);
    sizer->Add(m_nozzle_blob_sizer, 0, wxEXPAND);
    m_nozzle_blob_sizer->Show(false);

    // ---- Firmware print-option toggles (hidden until their fun2 capability bit is reported) ----

    // Purify Air at Print End (tri-state: internal circulation / exhaust)
    m_purify_air_at_print_end_sizer = new wxBoxSizer(wxVERTICAL);
    m_cb_purify_air_at_print_end    = add_checkbox(parent, m_purify_air_at_print_end_sizer, _L("Purify Air at Print End"));
    text_purify_air_context         = add_caption(parent, m_purify_air_at_print_end_sizer, _L(""));
    purify_air_switch_board = new SwitchBoard(parent, _L("Internal Circulation"), _L("Exhaust"), wxSize(FromDIP(300), FromDIP(26)));
    purify_air_switch_board->SetName("purify_air_mode"); // the selectors draw their labels, so a tool finds each by name
    purify_air_switch_board->Disable();
    m_purify_air_at_print_end_sizer->AddSpacer(FromDIP(5));
    m_purify_air_at_print_end_sizer->Add(purify_air_switch_board, 0, wxLEFT, FromDIP(caption_left));
    sizer->Add(m_purify_air_at_print_end_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));
    m_purify_air_at_print_end_sizer->Show(false);

    // Build plate alignment detection
    m_plate_align_sizer      = new wxBoxSizer(wxVERTICAL);
    m_cb_plate_align         = add_checkbox(parent, m_plate_align_sizer, _L("Alignment Detection"));
    text_plate_align_caption = add_caption(parent, m_plate_align_sizer, _L("Pauses printing when build plate misalignment is detected."));
    sizer->Add(m_plate_align_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));
    m_plate_align_sizer->Show(false);

    // Foreign Object Detection
    m_fod_check_sizer      = new wxBoxSizer(wxVERTICAL);
    m_cb_fod_check         = add_checkbox(parent, m_fod_check_sizer, _L("Foreign Object Detection"));
    text_fod_check_caption = add_caption(parent, m_fod_check_sizer, _L("Checks for any objects on the build plate at the start of a print to avoid collisions."));
    sizer->Add(m_fod_check_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));
    m_fod_check_sizer->Show(false);

    // Printed Part Displacement Detection
    m_displacement_detection_sizer      = new wxBoxSizer(wxVERTICAL);
    m_cb_displacement_detection         = add_checkbox(parent, m_displacement_detection_sizer, _L("Printed Part Displacement Detection"));
    text_displacement_detection_caption = add_caption(parent, m_displacement_detection_sizer, _L("Monitors the printed part during printing and alerts immediately if it shifts or collapses."));
    sizer->Add(m_displacement_detection_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));
    m_displacement_detection_sizer->Show(false);

    // Smart nozzle clumping detection (tri-mode: Auto / On / Off)
    m_smartnozzle_sizer = new wxBoxSizer(wxVERTICAL);
    text_smart_nozzle_blob = new Label(parent, _L("Nozzle Clumping Detection"));
    text_smart_nozzle_blob->SetFont(Label::Head_14);
    m_smartnozzle_sizer->Add(text_smart_nozzle_blob, 0, wxBOTTOM | wxALIGN_CENTER_VERTICAL, FromDIP(5));

    text_smart_nozzle_blob_mode_desc = add_caption(parent, m_smartnozzle_sizer, _L("Checks if the nozzle is clumping by filament or other foreign objects."));
    m_smartnozzle_sizer->AddSpacer(FromDIP(5));
    m_smart_nozzle_blob_mode_switch = new MultiSwitchButton(parent);
    m_smart_nozzle_blob_mode_switch->SetOptions({_L("Auto"), _L("On"), _L("Off")});
    m_smart_nozzle_blob_mode_switch->SetSelection(0);
    m_smartnozzle_sizer->Add(m_smart_nozzle_blob_mode_switch, 0, wxLEFT, FromDIP(caption_left));
    sizer->Add(m_smartnozzle_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));
    m_smartnozzle_sizer->Show(false);

    //Open Door Detection
    m_opendoor_sizer       = new wxBoxSizer(wxVERTICAL);
    m_cb_open_door         = add_checkbox(parent, m_opendoor_sizer, _L("Open Door Detection"));
    open_door_switch_board = new SwitchBoard(parent, _L("Notification"), _L("Pause printing"), wxSize(FromDIP(200), FromDIP(26)));
    open_door_switch_board->SetName("open_door_mode");
    open_door_switch_board->Disable();
    m_opendoor_sizer->Add(open_door_switch_board, 0, wxLEFT, FromDIP(caption_left));
    sizer->Add(m_opendoor_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));

    // Print status snapshot (enable path shows a confirm prompt; hidden until supported)
    m_snapshot_sizer     = new wxBoxSizer(wxVERTICAL);
    m_cb_snapshot_enable = add_checkbox(parent, m_snapshot_sizer, _L("Print Status Snapshot"));
    add_caption(parent, m_snapshot_sizer, _L("Automatically capture and upload print photos, showing defects during printing and the final result for remote viewing."));
    sizer->Add(m_snapshot_sizer, 0, wxEXPAND | wxBOTTOM, FromDIP(v_spacing));
    m_snapshot_sizer->Show(false);

      ai_monitoring_level_list->Connect(wxEVT_COMBOBOX, wxCommandEventHandler(PrintOptionsDialog::set_ai_monitor_sensitivity), NULL, this);

    // refine printer function options
    spaghetti_detection_level_list->Connect(wxEVT_COMBOBOX, wxCommandEventHandler(PrintOptionsDialog::set_spaghetti_detection_sensitivity), NULL, this);
    purgechutepileup_detection_level_list->Connect(wxEVT_COMBOBOX, wxCommandEventHandler(PrintOptionsDialog::set_purgechutepileup_detection_sensitivity), NULL, this);
    nozzleclumping_detection_level_list->Connect(wxEVT_COMBOBOX, wxCommandEventHandler(PrintOptionsDialog::set_nozzleclumping_detection_sensitivity), NULL, this);
    airprinting_detection_level_list->Connect(wxEVT_COMBOBOX, wxCommandEventHandler(PrintOptionsDialog::set_airprinting_detection_sensitivity), NULL, this);

    //ORCA apply frame margins at once
    line_sizer = new wxBoxSizer(wxHORIZONTAL);
    line_sizer->Add(sizer, 0, wxLEFT | wxRIGHT, FromDIP(15));
    return line_sizer;
}

wxString PrintOptionsDialog::sensitivity_level_to_label_string(enum AiMonitorSensitivityLevel level) {
    switch (level) {
    case LOW:
        return _L("Low");
    case MEDIUM:
        return _L("Medium");
    case HIGH:
        return _L("High");
    default:
        return "";
    }
    return "";
}

std::string PrintOptionsDialog::sensitivity_level_to_msg_string(enum AiMonitorSensitivityLevel level) {
    switch (level) {
    case LOW:
        return "low";
    case MEDIUM:
        return "medium";
    case HIGH:
        return "high";
    default:
        return "";
    }
    return "";
}

void PrintOptionsDialog::set_ai_monitor_sensitivity(wxCommandEvent &evt)
{
    int         level = ai_monitoring_level_list->GetSelection();
    std::string lvl   = sensitivity_level_to_msg_string((AiMonitorSensitivityLevel) level);

    if (obj && !lvl.empty()) {
        obj->command_xcam_control_ai_monitoring(m_cb_ai_monitoring->GetValue(), lvl);
    } else {
        BOOST_LOG_TRIVIAL(warning) << "print_option: obj is null or lvl = " << lvl;
    }
}

// refine printer function options
void PrintOptionsDialog::set_spaghetti_detection_sensitivity(wxCommandEvent &evt)
{
    int         level = spaghetti_detection_level_list->GetSelection();
    std::string lvl   = sensitivity_level_to_msg_string((AiMonitorSensitivityLevel) level);

    if (obj && !lvl.empty()) {
        obj->command_xcam_control_spaghetti_detection(m_cb_spaghetti_detection->GetValue(), lvl);
    } else {
        BOOST_LOG_TRIVIAL(warning) << "print_option: obj is null or lvl = " << lvl;
    }
}

void PrintOptionsDialog::set_purgechutepileup_detection_sensitivity(wxCommandEvent &evt)
{
    int         level = purgechutepileup_detection_level_list->GetSelection();
    std::string lvl   = sensitivity_level_to_msg_string((AiMonitorSensitivityLevel) level);

    if (obj && !lvl.empty()) {
        obj->command_xcam_control_purgechutepileup_detection(m_cb_purgechutepileup_detection->GetValue(), lvl);
    } else {
        BOOST_LOG_TRIVIAL(warning) << "print_option: obj is null or lvl = " << lvl;
    }
}

void PrintOptionsDialog::set_nozzleclumping_detection_sensitivity(wxCommandEvent &evt)
{
    int         level = nozzleclumping_detection_level_list->GetSelection();
    std::string lvl   = sensitivity_level_to_msg_string((AiMonitorSensitivityLevel) level);

    if (obj && !lvl.empty()) {
        obj->command_xcam_control_nozzleclumping_detection(m_cb_nozzleclumping_detection->GetValue(), lvl);
    } else {
        BOOST_LOG_TRIVIAL(warning) << "print_option: obj is null or lvl = " << lvl;
    }
}

void PrintOptionsDialog::set_airprinting_detection_sensitivity(wxCommandEvent &evt)
{
    int         level = airprinting_detection_level_list->GetSelection();
    std::string lvl   = sensitivity_level_to_msg_string((AiMonitorSensitivityLevel) level);

    if (obj && !lvl.empty()) {
        obj->command_xcam_control_airprinting_detection(m_cb_airprinting_detection->GetValue(), lvl);
    } else {
        BOOST_LOG_TRIVIAL(warning) << "print_option: obj is null or lvl = " << lvl;
    }
}

void PrintOptionsDialog::update_machine_obj(MachineObject *obj_)
{
    obj = obj_;
}

bool PrintOptionsDialog::Show(bool show)
{
    if (show) {
        wxGetApp().UpdateDlgDarkUI(this);
        CentreOnParent();
    }
    return DPIDialog::Show(show);
}

PrinterPartsDialog::PrinterPartsDialog(wxWindow* parent)
: DPIDialog(parent, wxID_ANY, _L("Printer Parts"), wxDefaultPosition, wxDefaultSize, wxCAPTION | wxCLOSE_BOX)
{
    SetBackgroundColour(*wxWHITE);

    wxBoxSizer *sizer = new wxBoxSizer(wxVERTICAL);

    wxBoxSizer* single_sizer = new wxBoxSizer(wxVERTICAL);
    single_panel = new wxPanel(this);
    single_panel->SetBackgroundColour(*wxWHITE);

    wxBoxSizer* multiple_sizer = new wxBoxSizer(wxVERTICAL);
    multiple_panel = new wxPanel(this);
    multiple_panel->SetBackgroundColour(*wxWHITE);

    /*single nozzle*/
    auto single_line = new wxPanel(single_panel, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxTAB_TRAVERSAL);
    single_line->SetBackgroundColour(wxColour("#A6A9AA"));

    //nozzle type
    wxBoxSizer* line_sizer_nozzle_type = new wxBoxSizer(wxHORIZONTAL);

    auto nozzle_type = new Label(single_panel, _L_CONTEXT(L_CONTEXT("Type", "Nozzle Type"), "Nozzle Type"));
    nozzle_type->SetFont(Label::Body_14);
    nozzle_type->SetMinSize(wxSize(FromDIP(180), -1));
    nozzle_type->SetMaxSize(wxSize(FromDIP(180), -1));
    nozzle_type->SetForegroundColour(STATIC_TEXT_CAPTION_COL);
    nozzle_type->Wrap(-1);

    nozzle_type_checkbox = new ComboBox(single_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(180), -1), 0, NULL, wxCB_READONLY);

    line_sizer_nozzle_type->Add(nozzle_type, 0, wxALIGN_CENTER, 5);
    line_sizer_nozzle_type->Add(0, 0, 1, wxEXPAND, 5);
    line_sizer_nozzle_type->Add(nozzle_type_checkbox, 0, wxALIGN_CENTER, 5);


    //nozzle diameter
    wxBoxSizer* line_sizer_nozzle_diameter = new wxBoxSizer(wxHORIZONTAL);
    auto nozzle_diameter  = new Label(single_panel, _L_CONTEXT(L_CONTEXT("Diameter", "Nozzle Diameter"), "Nozzle Diameter"));
    nozzle_diameter->SetFont(Label::Body_14);
    nozzle_diameter->SetMinSize(wxSize(FromDIP(180), -1));
    nozzle_diameter->SetMaxSize(wxSize(FromDIP(180), -1));
    nozzle_diameter->SetForegroundColour(STATIC_TEXT_CAPTION_COL);
    nozzle_diameter->Wrap(-1);

    nozzle_diameter_checkbox = new ComboBox(single_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(180), -1), 0, NULL, wxCB_READONLY);

    line_sizer_nozzle_diameter->Add(nozzle_diameter, 0, wxALIGN_CENTER, 5);
    line_sizer_nozzle_diameter->Add(0, 0, 1, wxEXPAND, 5);
    line_sizer_nozzle_diameter->Add(nozzle_diameter_checkbox, 0, wxALIGN_CENTER, 5);

    //nozzle flow type
    wxBoxSizer* line_sizer_nozzle_flowtype = new wxBoxSizer(wxHORIZONTAL);
    nozzle_flow_type_label = new Label(single_panel, _L_CONTEXT(L_CONTEXT("Flow", "Nozzle Flow"), "Nozzle Flow"));
    nozzle_flow_type_label->SetFont(Label::Body_14);
    nozzle_flow_type_label->SetMinSize(wxSize(FromDIP(180), -1));
    nozzle_flow_type_label->SetMaxSize(wxSize(FromDIP(180), -1));
    nozzle_flow_type_label->SetForegroundColour(STATIC_TEXT_CAPTION_COL);
    nozzle_flow_type_label->Wrap(-1);

    nozzle_flow_type_checkbox = new ComboBox(single_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(180), -1), 0, NULL, wxCB_READONLY);

    line_sizer_nozzle_flowtype->Add(nozzle_flow_type_label, 0, wxALIGN_CENTER, 5);
    line_sizer_nozzle_flowtype->Add(0, 0, 1, wxEXPAND, 5);
    line_sizer_nozzle_flowtype->Add(nozzle_flow_type_checkbox, 0, wxALIGN_CENTER, 5);

    wxSizer* h_tips_sizer = new wxBoxSizer(wxHORIZONTAL);
    change_nozzle_tips = new Label(single_panel, _L("Please change the nozzle settings on the printer."));
    change_nozzle_tips->SetFont(Label::Body_13);
    change_nozzle_tips->SetForegroundColour(STATIC_TEXT_CAPTION_COL);

    m_wiki_link = new Button(single_panel, "", "toolbar_wiki", 0, 15);
    m_wiki_link->SetToolTip(_L("Wiki Guide"));
    m_wiki_link->SetStyle(ButtonStyle::Confirm, ButtonType::Circle);
    m_wiki_link->SetCanFocus(false);
    m_wiki_link->Bind(wxEVT_LEFT_DOWN, &PrinterPartsDialog::OnWikiClicked, this);

    h_tips_sizer->Add(m_wiki_link);
    h_tips_sizer->Add(change_nozzle_tips, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(5));

    wxSizer* single_update_nozzle_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_single_update_nozzle_button = new Button(single_panel, _L("Refresh"));
    m_single_update_nozzle_button->SetBackgroundColor(btn_bg_green);
    m_single_update_nozzle_button->SetTextColor(wxColour("#FFFFFE"));
    m_single_update_nozzle_button->SetFont(Label::Body_14);
    m_single_update_nozzle_button->SetSize(wxSize(FromDIP(80), FromDIP(32)));
    m_single_update_nozzle_button->SetMinSize(wxSize(-1, FromDIP(32)));
    m_single_update_nozzle_button->Bind(wxEVT_BUTTON, &PrinterPartsDialog::OnNozzleRefresh, this);
    single_update_nozzle_sizer->Add(0, 0, 1, wxEXPAND, FromDIP(0));
    single_update_nozzle_sizer->Add(m_single_update_nozzle_button, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(18));

    single_sizer->Add(single_line, 0, wxEXPAND, 0);
    single_sizer->Add(0, 0, 0, wxTOP, FromDIP(15));
    single_sizer->Add(line_sizer_nozzle_type, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(10));
    single_sizer->Add(0, 0, 0, wxTOP, FromDIP(15));
    single_sizer->Add(line_sizer_nozzle_diameter, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(10));
    single_sizer->Add(0, 0, 0, wxTOP, FromDIP(15));
    single_sizer->Add(line_sizer_nozzle_flowtype, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(10));
    single_sizer->Add(0, 0, 0, wxTOP, FromDIP(10));
    single_sizer->Add(h_tips_sizer, 0, wxLEFT, FromDIP(10));
    single_sizer->Add(0, 0, 0, wxTOP, FromDIP(10));
    single_sizer->Add(single_update_nozzle_sizer, 0, wxLEFT | wxEXPAND, FromDIP(10));
    single_sizer->Add(0, 0, 0, wxTOP, FromDIP(10));

    single_panel->SetSizer(single_sizer);
    single_panel->Layout();
    single_panel->Fit();

    /*multiple nozzle*/
    auto multi_line = new wxPanel(multiple_panel, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxTAB_TRAVERSAL);
    multi_line->SetBackgroundColour(wxColour("#A6A9AA"));

    /*left*/
    auto leftTitle = new Label(multiple_panel, _L("Left Nozzle"));
    leftTitle->SetFont(::Label::Head_14);
    leftTitle->SetForegroundColour(StateColor::darkModeColorFor(wxColour("#2C2C2E")));

    wxBoxSizer *multiple_left_line_sizer = new wxBoxSizer(wxHORIZONTAL);
    auto multiple_left_nozzle_type = new Label(multiple_panel, _L_CONTEXT(L_CONTEXT("Type", "Nozzle Type"), "Nozzle Type"));
    multiple_left_nozzle_type->SetFont(Label::Body_14);
    multiple_left_nozzle_type->SetForegroundColour(STATIC_TEXT_CAPTION_COL);

    multiple_left_nozzle_type_checkbox = new ComboBox(multiple_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(180), -1), 0, NULL, wxCB_READONLY);

    auto multiple_left_nozzle_diameter = new Label(multiple_panel, _L_CONTEXT(L_CONTEXT("Diameter", "Nozzle Diameter"), "Nozzle Diameter"));
    multiple_left_nozzle_diameter->SetFont(Label::Body_14);
    multiple_left_nozzle_diameter->SetForegroundColour(STATIC_TEXT_CAPTION_COL);
    multiple_left_nozzle_diameter_checkbox = new ComboBox(multiple_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(140), -1), 0, NULL, wxCB_READONLY);

    auto multiple_left_nozzle_flow = new Label(multiple_panel, _L_CONTEXT(L_CONTEXT("Flow", "Nozzle Flow"), "Nozzle Flow"));
    multiple_left_nozzle_flow->SetFont(Label::Body_14);
    multiple_left_nozzle_flow->SetForegroundColour(STATIC_TEXT_CAPTION_COL);
    multiple_left_nozzle_flow_checkbox = new ComboBox(multiple_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(140), -1), 0, NULL, wxCB_READONLY);

    multiple_left_line_sizer->Add(multiple_left_nozzle_type, 0, wxALIGN_CENTER, 0);
    multiple_left_line_sizer->Add(0, 0, 0, wxLEFT, FromDIP(8));
    multiple_left_line_sizer->Add(multiple_left_nozzle_type_checkbox, 0, wxALIGN_CENTER, 0);
    multiple_left_line_sizer->Add(0, 0, 0, wxLEFT, FromDIP(15));
    multiple_left_line_sizer->Add(multiple_left_nozzle_diameter, 0, wxALIGN_CENTER, 0);
    multiple_left_line_sizer->Add(0, 0, 1, wxLEFT, FromDIP(8));
    multiple_left_line_sizer->Add(multiple_left_nozzle_diameter_checkbox, 0, wxALIGN_CENTER, 0);
    multiple_left_line_sizer->Add(0, 0, 0, wxLEFT, FromDIP(15));
    multiple_left_line_sizer->Add(multiple_left_nozzle_flow, 0, wxALIGN_CENTER, 0);
    multiple_left_line_sizer->Add(0, 0, 1, wxLEFT, FromDIP(8));
    multiple_left_line_sizer->Add(multiple_left_nozzle_flow_checkbox, 0, wxALIGN_CENTER, 0);

    /*right*/
    auto rightTitle = new Label(multiple_panel, _L("Right Nozzle"));
    rightTitle->SetFont(::Label::Head_14);
    rightTitle->SetForegroundColour(StateColor::darkModeColorFor(wxColour("#2C2C2E")));

    wxBoxSizer *multiple_right_line_sizer  = new wxBoxSizer(wxHORIZONTAL);
    auto        multiple_right_nozzle_type = new Label(multiple_panel, _L_CONTEXT(L_CONTEXT("Type", "Nozzle Type"), "Nozzle Type"));
    multiple_right_nozzle_type->SetFont(Label::Body_14);
    multiple_right_nozzle_type->SetForegroundColour(STATIC_TEXT_CAPTION_COL);

    multiple_right_nozzle_type_checkbox = new ComboBox(multiple_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(180), -1), 0, NULL, wxCB_READONLY);

    auto multiple_right_nozzle_diameter = new Label(multiple_panel, _L_CONTEXT(L_CONTEXT("Diameter", "Nozzle Diameter"), "Nozzle Diameter"));
    multiple_right_nozzle_diameter->SetFont(Label::Body_14);
    multiple_right_nozzle_diameter->SetForegroundColour(STATIC_TEXT_CAPTION_COL);
    multiple_right_nozzle_diameter_checkbox = new ComboBox(multiple_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(140), -1), 0, NULL, wxCB_READONLY);

    auto multiple_right_nozzle_flow = new Label(multiple_panel, _L_CONTEXT(L_CONTEXT("Flow", "Nozzle Flow"), "Nozzle Flow"));
    multiple_right_nozzle_flow->SetFont(Label::Body_14);
    multiple_right_nozzle_flow->SetForegroundColour(STATIC_TEXT_CAPTION_COL);
    multiple_right_nozzle_flow_checkbox = new ComboBox(multiple_panel, wxID_ANY, wxEmptyString, wxDefaultPosition, wxSize(FromDIP(140), -1), 0, NULL, wxCB_READONLY);

    multiple_right_line_sizer->Add(multiple_right_nozzle_type, 0, wxALIGN_CENTER, 0);
    multiple_right_line_sizer->Add(0, 0, 0, wxLEFT, FromDIP(8));
    multiple_right_line_sizer->Add(multiple_right_nozzle_type_checkbox, 0, wxALIGN_CENTER, 0);
    multiple_right_line_sizer->Add(0, 0, 0, wxLEFT, FromDIP(15));
    multiple_right_line_sizer->Add(multiple_right_nozzle_diameter, 0, wxALIGN_CENTER, 0);
    multiple_right_line_sizer->Add(0, 0, 1, wxLEFT, FromDIP(8));
    multiple_right_line_sizer->Add(multiple_right_nozzle_diameter_checkbox, 0, wxALIGN_CENTER, 0);
    multiple_right_line_sizer->Add(0, 0, 0, wxLEFT, FromDIP(15));
    multiple_right_line_sizer->Add(multiple_right_nozzle_flow, 0, wxALIGN_CENTER, 0);
    multiple_right_line_sizer->Add(0, 0, 1, wxLEFT, FromDIP(8));
    multiple_right_line_sizer->Add(multiple_right_nozzle_flow_checkbox, 0, wxALIGN_CENTER, 0);

    multiple_change_nozzle_tips = new Label(multiple_panel, _L("Please change the nozzle settings on the printer."));
    multiple_change_nozzle_tips->SetFont(Label::Body_13);
    multiple_change_nozzle_tips->SetForegroundColour(STATIC_TEXT_CAPTION_COL);

    multiple_wiki_link = new Button(multiple_panel, "", "toolbar_wiki", 0, 15);
    multiple_wiki_link->SetToolTip(_L("Wiki Guide"));
    multiple_wiki_link->SetStyle(ButtonStyle::Confirm, ButtonType::Circle);
    multiple_wiki_link->SetCanFocus(false);
    multiple_wiki_link->Bind(wxEVT_LEFT_DOWN, &PrinterPartsDialog::OnWikiClicked, this);

    wxSizer* multiple_change_tips_sizer = new wxBoxSizer(wxHORIZONTAL);
    multiple_change_tips_sizer->Add(multiple_wiki_link);
    multiple_change_tips_sizer->Add(multiple_change_nozzle_tips, 0, wxLEFT | wxALIGN_CENTER_VERTICAL, FromDIP(5));

    wxSizer* multiple_update_nozzle_sizer = new wxBoxSizer(wxHORIZONTAL);
    m_multiple_update_nozzle_button = new Button(multiple_panel, _L("Refresh"));
    m_multiple_update_nozzle_button->SetBackgroundColor(btn_bg_green);
    m_multiple_update_nozzle_button->SetTextColor(wxColour("#FFFFFE"));
    m_multiple_update_nozzle_button->SetFont(Label::Body_14);
    m_multiple_update_nozzle_button->SetSize(wxSize(FromDIP(80), FromDIP(32)));
    m_multiple_update_nozzle_button->SetMinSize(wxSize(-1, FromDIP(32)));
    m_multiple_update_nozzle_button->Bind(wxEVT_BUTTON, &PrinterPartsDialog::OnNozzleRefresh, this);
    multiple_update_nozzle_sizer->Add(0, 0, 1, wxEXPAND, FromDIP(0));
    multiple_update_nozzle_sizer->Add(m_multiple_update_nozzle_button, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(18));

    multiple_sizer->Add(multi_line, 0, wxEXPAND, 0);
    multiple_sizer->Add(0, 0, 0, wxTOP, FromDIP(15));
    multiple_sizer->Add(leftTitle, 0, wxLEFT, FromDIP(18));
    multiple_sizer->Add(0, 0, 0, wxTOP, FromDIP(8));
    multiple_sizer->Add(multiple_left_line_sizer, 0, wxALIGN_CENTER|wxLEFT|wxRIGHT, FromDIP(18));
    multiple_sizer->Add(0, 0, 0, wxTOP, FromDIP(24));
    multiple_sizer->Add(rightTitle, 0, wxLEFT, FromDIP(18));
    multiple_sizer->Add(0, 0, 0, wxTOP, FromDIP(8));
    multiple_sizer->Add(multiple_right_line_sizer, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(18));
    multiple_sizer->Add(0, 0, 0, wxTOP, FromDIP(20));
    multiple_sizer->Add(multiple_change_tips_sizer, 0, wxLEFT, FromDIP(18));
    multiple_sizer->Add(0, 0, 0, wxTOP, FromDIP(10));
    multiple_sizer->Add(multiple_update_nozzle_sizer, 0, wxLEFT | wxEXPAND, FromDIP(10));
    multiple_sizer->Add(0, 0, 0, wxTOP, FromDIP(10));

    multiple_panel->SetSizer(multiple_sizer);
    multiple_panel->Layout();
    multiple_panel->Fit();

    /*OPCP: one row per tool and per spare nozzle, filled in UpdateOpcpParts*/
    opcp_panel = new wxPanel(this);
    opcp_panel->SetBackgroundColour(*wxWHITE);
    auto opcp_line = new wxPanel(opcp_panel, wxID_ANY, wxDefaultPosition, wxSize(-1, 1), wxTAB_TRAVERSAL);
    opcp_line->SetBackgroundColour(wxColour("#A6A9AA"));
    opcp_grid = new wxFlexGridSizer(4, FromDIP(12), FromDIP(24));

    auto opcp_tips = new Label(opcp_panel, _L("Please change the nozzle settings on the printer."));
    opcp_tips->SetFont(Label::Body_13);
    opcp_tips->SetForegroundColour(STATIC_TEXT_CAPTION_COL);

    m_opcp_update_nozzle_button = new Button(opcp_panel, _L("Refresh"));
    m_opcp_update_nozzle_button->SetBackgroundColor(btn_bg_green);
    m_opcp_update_nozzle_button->SetTextColor(wxColour("#FFFFFE"));
    m_opcp_update_nozzle_button->SetFont(Label::Body_14);
    m_opcp_update_nozzle_button->SetSize(wxSize(FromDIP(80), FromDIP(32)));
    m_opcp_update_nozzle_button->SetMinSize(wxSize(-1, FromDIP(32)));
    m_opcp_update_nozzle_button->Bind(wxEVT_BUTTON, &PrinterPartsDialog::OnNozzleRefresh, this);
    wxSizer* opcp_update_nozzle_sizer = new wxBoxSizer(wxHORIZONTAL);
    opcp_update_nozzle_sizer->Add(0, 0, 1, wxEXPAND, FromDIP(0));
    opcp_update_nozzle_sizer->Add(m_opcp_update_nozzle_button, 0, wxALIGN_CENTER | wxLEFT | wxRIGHT, FromDIP(18));

    wxBoxSizer* opcp_sizer = new wxBoxSizer(wxVERTICAL);
    opcp_sizer->Add(opcp_line, 0, wxEXPAND, 0);
    opcp_sizer->Add(opcp_grid, 0, wxALL, FromDIP(18));
    opcp_sizer->Add(opcp_tips, 0, wxLEFT, FromDIP(18));
    opcp_sizer->Add(0, 0, 0, wxTOP, FromDIP(10));
    opcp_sizer->Add(opcp_update_nozzle_sizer, 0, wxLEFT | wxEXPAND, FromDIP(10));
    opcp_sizer->Add(0, 0, 0, wxTOP, FromDIP(10));
    opcp_panel->SetSizer(opcp_sizer);

    /*inset data*/
    sizer->Add(single_panel, 0, wxEXPAND, 0);
    sizer->Add(multiple_panel, 0, wxEXPAND, 0);
    sizer->Add(opcp_panel, 0, wxEXPAND, 0);
    single_panel->Hide();
    opcp_panel->Hide();
    SetSizerAndFit(sizer);
    Layout();
    wxGetApp().UpdateDlgDarkUI(this);
}

PrinterPartsDialog::~PrinterPartsDialog() {}

void PrinterPartsDialog::on_dpi_changed(const wxRect& suggested_rect) {
    m_single_update_nozzle_button->SetMinSize(wxSize(-1, FromDIP(32)));
    m_single_update_nozzle_button->SetCornerRadius(FromDIP(16));
    m_single_update_nozzle_button->Rescale();

    m_multiple_update_nozzle_button->SetMinSize(wxSize(-1, FromDIP(32)));
    m_multiple_update_nozzle_button->SetCornerRadius(FromDIP(16));
    m_multiple_update_nozzle_button->Rescale();

    m_opcp_update_nozzle_button->SetMinSize(wxSize(-1, FromDIP(32)));
    m_opcp_update_nozzle_button->SetCornerRadius(FromDIP(16));
    m_opcp_update_nozzle_button->Rescale();

    Fit();
}
void PrinterPartsDialog::update_machine_obj(MachineObject* obj_) { if (obj_) { obj = obj_; }}
bool PrinterPartsDialog::Show(bool show)
{
    if (show) {
        wxGetApp().UpdateDlgDarkUI(this);
        CentreOnParent();

        /*disable editing*/
        EnableEditing(false);
        assert(DevPrinterConfigUtil::get_printer_can_set_nozzle(obj->printer_type) == false);/*editing is not supported*/

        if (obj->is_opcp()) {
            single_panel->Hide();
            multiple_panel->Hide();
            opcp_panel->Show();
            UpdateOpcpParts();
            m_opcp_update_nozzle_button->Show(obj->is_support_refresh_nozzle);
        } else if (obj->GetExtderSystem()->GetTotalExtderSize() <= 1) {
            opcp_panel->Hide();
            single_panel->Show();
            multiple_panel->Hide();

            auto type     = obj->GetExtderSystem()->GetNozzleType(MAIN_EXTRUDER_ID);
            auto diameter = obj->GetExtderSystem()->GetNozzleDiameter(MAIN_EXTRUDER_ID);
            nozzle_type_checkbox->SetValue(GetString(type));
            nozzle_diameter_checkbox->SetValue(format_nozzle_diameter(diameter));

            // nozzle flow type
            nozzle_flow_type_label->Show(obj->is_nozzle_flow_type_supported());
            nozzle_flow_type_checkbox->Show(obj->is_nozzle_flow_type_supported());
            if (obj->is_nozzle_flow_type_supported())
            {
                auto flow_type = obj->GetExtderSystem()->GetNozzleFlowType(MAIN_EXTRUDER_ID);
                nozzle_flow_type_checkbox->SetValue(GetString(flow_type));
            }
            if (obj->is_support_refresh_nozzle) {
                m_single_update_nozzle_button->Show();
            } else {
                m_single_update_nozzle_button->Hide();
            }
        } else {
            single_panel->Hide();
            opcp_panel->Hide();
            multiple_panel->Show();

            //left
            auto type      = obj->GetExtderSystem()->GetNozzleType(DEPUTY_EXTRUDER_ID);
            auto diameter  = obj->GetExtderSystem()->GetNozzleDiameter(DEPUTY_EXTRUDER_ID);
            auto flow_type = obj->GetExtderSystem()->GetNozzleFlowType(DEPUTY_EXTRUDER_ID);
            multiple_left_nozzle_type_checkbox->SetValue(GetString(type));
            multiple_left_nozzle_diameter_checkbox->SetValue(format_nozzle_diameter(diameter));
            multiple_left_nozzle_flow_checkbox->SetValue(GetString(flow_type));

            //right
            type      = obj->GetExtderSystem()->GetNozzleType(MAIN_EXTRUDER_ID);
            diameter  = obj->GetExtderSystem()->GetNozzleDiameter(MAIN_EXTRUDER_ID);
            flow_type = obj->GetExtderSystem()->GetNozzleFlowType(MAIN_EXTRUDER_ID);
            multiple_right_nozzle_type_checkbox->SetValue(GetString(type));
            multiple_right_nozzle_diameter_checkbox->SetValue(format_nozzle_diameter(diameter));
            multiple_right_nozzle_flow_checkbox->SetValue(GetString(flow_type));

            if (obj->is_support_refresh_nozzle) {
                m_multiple_update_nozzle_button->Show();
            } else {
                m_multiple_update_nozzle_button->Hide();
            }
        }

        GetSizer()->SetSizeHints(this);
        Layout();
        Fit();
    }
    return DPIDialog::Show(show);
}

void PrinterPartsDialog::UpdateOpcpParts()
{
    std::vector<std::vector<wxString>> rows;
    rows.push_back({wxEmptyString, _L_CONTEXT(L_CONTEXT("Type", "Nozzle Type"), "Nozzle Type"),
                    _L_CONTEXT(L_CONTEXT("Diameter", "Nozzle Diameter"), "Nozzle Diameter"), _L_CONTEXT(L_CONTEXT("Flow", "Nozzle Flow"), "Nozzle Flow")});
    const DevExtderSystem* tools = obj->GetExtderSystem();
    for (int tool = 0; tool < tools->GetTotalExtderCount(); ++tool) {
        rows.push_back({wxString::Format(_L("Tool %d"), tool + 1), GetString(tools->GetNozzleType(tool)),
                        format_nozzle_diameter(tools->GetNozzleDiameter(tool)), GetString(tools->GetNozzleFlowType(tool))});
    }
    int spare_number = 0;
    for (const auto& [id, spare] : obj->GetNozzleSystem()->GetOpcpSpareNozzles()) {
        // TRN %d numbers the nozzles a printer holds off its tools, such as in a rack, from 1.
        rows.push_back({wxString::Format(_L("Spare nozzle %d"), ++spare_number), GetString(spare.GetNozzleType()),
                        format_nozzle_diameter(spare.GetNozzleDiameter()), GetString(spare.GetNozzleFlowType())});
    }
    if (rows == m_opcp_rows)
        return;
    m_opcp_rows = rows;

    // The first row and the first column name the others.
    opcp_grid->Clear(true);
    for (std::size_t row = 0; row < rows.size(); ++row) {
        for (std::size_t column = 0; column < rows[row].size(); ++column) {
            const bool heading = row == 0 || column == 0;
            auto       cell    = new Label(opcp_panel, rows[row][column]);
            cell->SetFont(heading ? ::Label::Head_14 : ::Label::Body_14);
            cell->SetForegroundColour(heading ? wxColour("#2C2C2E") : STATIC_TEXT_CAPTION_COL);
            opcp_grid->Add(cell, 0, wxALIGN_CENTER_VERTICAL);
        }
    }
    wxGetApp().UpdateDlgDarkUI(this);
    opcp_panel->Layout();
}

void PrinterPartsDialog::EnableEditing(bool enable) {

    nozzle_type_checkbox->Enable(enable);
    nozzle_diameter_checkbox->Enable(enable);
    nozzle_flow_type_checkbox->Enable(enable);

    multiple_left_nozzle_type_checkbox->Enable(enable);
    multiple_left_nozzle_diameter_checkbox->Enable(enable);
    multiple_left_nozzle_flow_checkbox->Enable(enable);

    multiple_right_nozzle_type_checkbox->Enable(enable);
    multiple_right_nozzle_diameter_checkbox->Enable(enable);
    multiple_right_nozzle_flow_checkbox->Enable(enable);

    change_nozzle_tips->Show(!enable);
    multiple_change_nozzle_tips->Show(!enable);
}

wxString PrinterPartsDialog::GetString(NozzleType nozzle_type) const {
    switch (nozzle_type) {
        case Slic3r::ntHardenedSteel:   return _L("Hardened Steel");
        case Slic3r::ntStainlessSteel:  return _L("Stainless Steel");
        case Slic3r::ntTungstenCarbide: return _L("Tungsten Carbide");
        case Slic3r::ntBrass:           return _L("Brass");
        case Slic3r::ntE3D:             return "E3D";
        default: break;
    }

    return _L("Unknown");
}

wxString PrinterPartsDialog::GetString(NozzleFlowType nozzle_flow_type) const {
    switch (nozzle_flow_type) {
        case Slic3r::S_FLOW: return _L("Standard");
        case Slic3r::H_FLOW: return _L("High flow");
        case Slic3r::U_FLOW: return _L("TPU High flow");
        case Slic3r::E_FLOW: return _L("E3D High Flow");
        default: break;
    }

    return wxEmptyString;
}

void PrinterPartsDialog::OnWikiClicked(wxMouseEvent& e)
{
    if (!obj) { return; }

    const wxString& url = obj->get_nozzle_replace_url();
    if (!url.IsEmpty()) {
        wxLaunchDefaultBrowser(url);
    } else {
        wxMessageBox(_L("No wiki link available for this printer."), _L("Error"), wxOK | wxICON_ERROR, this);
    }
}// PrinterPartsDialog::OnWikiClicked

void PrinterPartsDialog::OnNozzleRefresh(wxCommandEvent& e)
{
    if (!obj) { return; }

    BOOST_LOG_TRIVIAL(info) << "Send refresh nozzle command.";
    obj->command_refresh_nozzle();
}

void PrinterPartsDialog::UpdateNozzleInfo(){
    /* nozzle in checking*/
    if (obj->GetNozzleSystem()->IsRefreshing()) {
        if (single_panel->IsShown()) {
            m_single_update_nozzle_button->SetLabel(_L("Refreshing"));
            m_single_update_nozzle_button->Disable();
        } else if (multiple_panel->IsShown()) {
            m_multiple_update_nozzle_button->SetLabel(_L("Refreshing"));
            m_multiple_update_nozzle_button->Disable();
        } else if (opcp_panel->IsShown()) {
            m_opcp_update_nozzle_button->SetLabel(_L("Refreshing"));
            m_opcp_update_nozzle_button->Disable();
        }
        BOOST_LOG_TRIVIAL(info) << "Nozzle state in refreshing.";
        Layout();
        Fit();
        return;
    } else {
        if (single_panel->IsShown()) {
            m_single_update_nozzle_button->SetLabel(_L("Refresh"));
            m_single_update_nozzle_button->Enable();
        } else if (multiple_panel->IsShown()) {
            m_multiple_update_nozzle_button->SetLabel(_L("Refresh"));
            m_multiple_update_nozzle_button->Enable();
        } else if (opcp_panel->IsShown()) {
            m_opcp_update_nozzle_button->SetLabel(_L("Refresh"));
            m_opcp_update_nozzle_button->Enable();
        }
        BOOST_LOG_TRIVIAL(info) << "Nozzle state in idle.";
    }

    if (opcp_panel->IsShown()) {
        UpdateOpcpParts();
    } else if (single_panel->IsShown()) {
        auto type     = obj->GetExtderSystem()->GetNozzleType(MAIN_EXTRUDER_ID);
        auto diameter = obj->GetExtderSystem()->GetNozzleDiameter(MAIN_EXTRUDER_ID);
        nozzle_type_checkbox->SetValue(GetString(type));
        nozzle_diameter_checkbox->SetValue(format_nozzle_diameter(diameter));

        // nozzle flow type
        nozzle_flow_type_label->Show(obj->is_nozzle_flow_type_supported());
        nozzle_flow_type_checkbox->Show(obj->is_nozzle_flow_type_supported());
        if (obj->is_nozzle_flow_type_supported())
        {
            auto flow_type = obj->GetExtderSystem()->GetNozzleFlowType(MAIN_EXTRUDER_ID);
            nozzle_flow_type_checkbox->SetValue(GetString(flow_type));
        }
    } else if(multiple_panel->IsShown()){
        //left
        auto type      = obj->GetExtderSystem()->GetNozzleType(DEPUTY_EXTRUDER_ID);
        auto diameter  = obj->GetExtderSystem()->GetNozzleDiameter(DEPUTY_EXTRUDER_ID);
        auto flow_type = obj->GetExtderSystem()->GetNozzleFlowType(DEPUTY_EXTRUDER_ID);
        multiple_left_nozzle_type_checkbox->SetValue(GetString(type));
        multiple_left_nozzle_diameter_checkbox->SetValue(format_nozzle_diameter(diameter));
        multiple_left_nozzle_flow_checkbox->SetValue(GetString(flow_type));

        //right
        type      = obj->GetExtderSystem()->GetNozzleType(MAIN_EXTRUDER_ID);
        diameter  = obj->GetExtderSystem()->GetNozzleDiameter(MAIN_EXTRUDER_ID);
        flow_type = obj->GetExtderSystem()->GetNozzleFlowType(MAIN_EXTRUDER_ID);
        multiple_right_nozzle_type_checkbox->SetValue(GetString(type));
        multiple_right_nozzle_diameter_checkbox->SetValue(format_nozzle_diameter(diameter));
        multiple_right_nozzle_flow_checkbox->SetValue(GetString(flow_type));
    }

    Layout();
    Fit();
}

}} // namespace Slic3r::GUI
