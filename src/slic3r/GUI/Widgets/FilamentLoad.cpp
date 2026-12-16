#include "FilamentLoad.hpp"
#include "../I18N.hpp"
#include "../DeviceCore/DevFilaSystem.h"

#include <wx/anybutton.h>
#include <wx/checklst.h>
#include <wx/gdicmn.h>
#include "slic3r/GUI/Widgets/StepCtrl.hpp"
#include "slic3r/GUI/Widgets/AMSItem.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include <string>
#include <vector>
#include <wx/colour.h>
#include <wx/simplebook.h>
#include <wx/dcgraph.h>

#include <boost/log/trivial.hpp>
#include <wx/string.h>
#include "slic3r/GUI/DeviceManager.hpp"

class wxWindow;


namespace Slic3r {
    namespace GUI {

FilamentLoad::FilamentLoad(wxWindow* parent, wxWindowID id, const wxPoint& pos, const wxSize& size)
    : wxSimplebook(parent, wxID_ANY, pos, size)
{
    SetBackgroundColour(*wxWHITE);
    m_filament_load_steps = new FilamentStepIndicator(this, wxID_ANY);
    m_filament_unload_steps = new ::FilamentStepIndicator(this, wxID_ANY);
    m_filament_vt_load_steps = new ::FilamentStepIndicator(this, wxID_ANY);

    this->AddPage(m_filament_load_steps, wxEmptyString, false);
    this->AddPage(m_filament_unload_steps, wxEmptyString, false);
    this->AddPage(m_filament_vt_load_steps, wxEmptyString, false);
    //UpdateStepCtrl(false);

    FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_IDLE]                = _L("Idling...");
    FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_HEAT_NOZZLE]         = _L("Heat the nozzle");
    FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CUT_FILAMENT]        = _L("Cut filament");
    FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PULL_CURR_FILAMENT]  = _L("Pull back the current filament");
    FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PUSH_NEW_FILAMENT]   = _L("Push new filament into extruder");
    FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_GRAB_NEW_FILAMENT]   = _L("Grab new filament");
    FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PURGE_OLD_FILAMENT]  = _L("Purge old filament");
    //FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_FEED_FILAMENT]       = _L("Feed Filament");
    FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CONFIRM_EXTRUDED]    = _L("Confirm extruded");
    FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CHECK_POSITION]      = _L("Check filament location");

    // Orca: labels for the device-numbered steps carried by the AMS (ams.cfs). Overlapping steps
    // reuse the wording above so the current-step highlight (driven by the legacy ams_status_sub
    // path) still text-matches; the switch/hotend/cooling and Filament Track Switch steps are new.
    // STEP_CHECK_POSITION and STEP_CONFIRM_EXTRUDED share code 0x08, so CONFIRM is assigned first
    // and CHECK_POSITION last, leaving code 0x08 mapped to "Check filament location" as on device.
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_IDLE]                = _L("Idling...");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_PAUSE]               = _L_CONTEXT("Pause", "Verb");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_HEAT_NOZZLE]         = _L("Heat the nozzle");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_CUT_FILAMENT]        = _L("Cut filament");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_PULL_CURR_FILAMENT]  = _L("Pull back the current filament");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_PUSH_NEW_FILAMENT]   = _L("Push new filament into extruder");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_GRAB_NEW_FILAMENT]   = _L("Grab new filament");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_PURGE_OLD_FILAMENT]  = _L("Purge old filament");
    // TRN Filament change step: the printer switches to the other extruder.
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_SWITCH_EXTRUDER]     = _L("Switch extruder");
    // TRN Filament change step: the printer switches to another hotend.
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_SWITCH_HOTEND]       = _L("Switch hotend");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_AMS_FILA_COOLING]    = _L("Wait for AMS cooling");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_PUSH_SWITCHER_FILA]  = _L("Switch current filament at Filament Track Switch");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_PULL_SWITCHER_FILA]  = _L("Pull back current filament at Filament Track Switch");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_SWITCHER_SWITCH]     = _L("Switch track at Filament Track Switch");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_CONFIRM_EXTRUDED]    = _L("Confirm extruded");
    DEV_FILAMENT_CHANGE_STEP_STRING[DevFilamentStep::STEP_CHECK_POSITION]      = _L("Check filament location");
}

void FilamentLoad::SetFilamentStep(FilamentStep item_idx, FilamentStepType f_type)
{
    if (item_idx == FilamentStep::STEP_IDLE) {
        m_filament_load_steps->Idle();
        m_filament_unload_steps->Idle();
        m_filament_vt_load_steps->Idle();
        if (IsShown()) {Hide(); }
        return;
    }

    if (!IsShown()) {Show();}
    wxString step_str = wxEmptyString;
    if (item_idx < FilamentStep::STEP_COUNT) {
        step_str = FILAMENT_CHANGE_STEP_STRING[item_idx];
    }

    auto step_control = m_filament_load_steps;
    if (f_type == FilamentStepType::STEP_TYPE_LOAD) {
        step_control = m_filament_load_steps;
        if (item_idx > 0 && item_idx < FilamentStep::STEP_COUNT) {
            if (GetSelection() != 0) {
                SetSelection(0);
            }
            m_filament_load_steps->SelectItem(m_filament_load_steps->GetItemUseText(step_str));
        }
        else {
            m_filament_load_steps->Idle();
            Hide();
            Layout();
        }
    }
    else if (f_type == FilamentStepType::STEP_TYPE_UNLOAD) {
        step_control = m_filament_unload_steps;
        if (item_idx > 0 && item_idx < FilamentStep::STEP_COUNT) {
            if (GetSelection() != 1) {
                SetSelection(1);
                Layout();
            }
            m_filament_unload_steps->SelectItem(m_filament_unload_steps->GetItemUseText(step_str));
        }
        else {
            m_filament_unload_steps->Idle();
            Hide();
            Layout();
        }
    }
    else if (f_type == FilamentStepType::STEP_TYPE_VT_LOAD) {
        step_control = m_filament_vt_load_steps;
        SetSelection(2);
        Layout();
        if (item_idx > 0 && item_idx < FilamentStep::STEP_COUNT) {
            if (item_idx == STEP_CONFIRM_EXTRUDED) {
                m_filament_vt_load_steps->SelectItem(2);
            }
            else {
                m_filament_vt_load_steps->SelectItem(m_filament_vt_load_steps->GetItemUseText(step_str));
            }
        }
        else {
            m_filament_vt_load_steps->Idle();
            Hide();
            Layout();
        }
    }
    else {
        step_control = m_filament_load_steps;
        if (item_idx > 0 && item_idx < FilamentStep::STEP_COUNT) {
            SetSelection(0);
            m_filament_load_steps->SelectItem(m_filament_load_steps->GetItemUseText(step_str));
        }
        else {
            m_filament_load_steps->Idle();
            Hide();
            Layout();
        }
    }

    // TRN AMS unit number, then slot number
    wxString slot_info = wxString::Format(_L("AMS-%d-%d Slot"), m_ams_id, m_slot_id);
    step_control->SetSlotInformation(slot_info);
}

bool FilamentLoad::SetOpcpStep(int sub, FilamentStepType f_type)
{
    if (sub < 0x02 || sub > 0x09) {
        SetFilamentStep(FilamentStep::STEP_IDLE, f_type);
        return false;
    }
    if (!IsShown())
        Show();

    const int page = f_type == FilamentStepType::STEP_TYPE_UNLOAD ? 1 : f_type == FilamentStepType::STEP_TYPE_VT_LOAD ? 2 : 0;
    ::FilamentStepIndicator* step_control = page == 1 ? m_filament_unload_steps : page == 2 ? m_filament_vt_load_steps : m_filament_load_steps;
    if (GetSelection() != page) {
        SetSelection(page);
        Layout();
    }
    // 0x09 is a step the printer cannot tell: the one shown last stays.
    if (sub != 0x09) {
        const int item = step_control->GetItemUseText(OpcpStepLabel(sub));
        if (item >= 0)
            step_control->SelectItem(item);
    }
    return true;
}

wxString FilamentLoad::OpcpStepLabel(int sub)
{
    switch (sub) {
    case 0x02: return FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_HEAT_NOZZLE];
    case 0x03: return FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CUT_FILAMENT];
    case 0x04: return FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PULL_CURR_FILAMENT];
    case 0x05: return FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PUSH_NEW_FILAMENT];
    case 0x06: return FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CONFIRM_EXTRUDED];
    case 0x07: return FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PURGE_OLD_FILAMENT];
    case 0x08: return FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CHECK_POSITION];
    default: return wxString();
    }
}

void FilamentLoad::SetupOpcpSteps(MachineObject* obj_, bool has_fila_to_switch)
{
    // Without ams.cfs, the steps OPCP lists for each kind of change in the order they run: a load
    // from a box into a tool that holds filament, one into an empty tool, a load from a spool holder,
    // and an unload.
    std::vector<int> load_steps     = has_fila_to_switch ? std::vector<int>{0x02, 0x03, 0x04, 0x05, 0x07} : std::vector<int>{0x02, 0x05, 0x07};
    std::vector<int> vt_load_steps  = {0x02, 0x05, 0x06, 0x07};
    std::vector<int> unload_steps   = {0x02, 0x03, 0x04};
    const auto&      reported_steps = obj_->GetFilaSystem()->GetFilamentChangeSteps();
    if (!reported_steps.empty()) {
        load_steps.assign(reported_steps.begin(), reported_steps.end());
        vt_load_steps = unload_steps = load_steps;
    }
    for (const int step : load_steps)
        m_filament_load_steps->AppendItem(OpcpStepLabel(step));
    for (const int step : vt_load_steps)
        m_filament_vt_load_steps->AppendItem(OpcpStepLabel(step));
    for (const int step : unload_steps)
        m_filament_unload_steps->AppendItem(OpcpStepLabel(step));
    m_filament_unload_steps->SetHeading(_L("Unloading"));

    Layout();
    Fit();
}

void FilamentLoad::SetupSteps(MachineObject* obj_, bool has_fila_to_switch) {
    m_filament_load_steps->DeleteAllItems();
    m_filament_unload_steps->DeleteAllItems();
    m_filament_vt_load_steps->DeleteAllItems();
    // Only an OPCP printer's unload page reads "Unloading"; the panel is shared by every printer.
    m_filament_unload_steps->SetHeading(wxString());

    if (obj_ && obj_->is_opcp()) {
        SetupOpcpSteps(obj_, has_fila_to_switch);
        return;
    }

    // Orca: newer firmware sends the exact change-step sequence through the AMS (ams.cfs). When
    // present, build the visible steps straight from that list and skip the hardcoded per-model
    // sequences below. Inert on current firmware: the list is empty, so this branch is skipped and
    // the legacy logic runs unchanged.
    if (obj_ && obj_->GetFilaSystem() && !obj_->GetFilaSystem()->GetFilamentChangeSteps().empty()) {
        const auto& steps = obj_->GetFilaSystem()->GetFilamentChangeSteps();
        for (auto step : steps) {
            auto iter = DEV_FILAMENT_CHANGE_STEP_STRING.find(step);
            if (iter == DEV_FILAMENT_CHANGE_STEP_STRING.end()) {
                BOOST_LOG_TRIVIAL(error) << "Unknown filament change step: " << static_cast<int>(step);
                continue;
            }

            m_filament_load_steps->AppendItem(iter->second);
            m_filament_unload_steps->AppendItem(iter->second);
            m_filament_vt_load_steps->AppendItem(iter->second);
        }

        Layout();
        Fit();
        return;
    }

    if (m_ams_model == AMSModel::GENERIC_AMS || m_ext_model == AMSModel::N3F_AMS || m_ext_model == AMSModel::N3S_AMS) {
        if (has_fila_to_switch) {
            m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_HEAT_NOZZLE]);
            m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CUT_FILAMENT]);
            m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PULL_CURR_FILAMENT]);
            m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PUSH_NEW_FILAMENT]);
            m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PURGE_OLD_FILAMENT]);
        }
        else {
            m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_HEAT_NOZZLE]);
            m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PUSH_NEW_FILAMENT]);
            m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PURGE_OLD_FILAMENT]);
        }

        m_filament_vt_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_HEAT_NOZZLE]);
        m_filament_vt_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PUSH_NEW_FILAMENT]);
        m_filament_vt_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_GRAB_NEW_FILAMENT]);
        m_filament_vt_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PURGE_OLD_FILAMENT]);

        m_filament_unload_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_HEAT_NOZZLE]);
        m_filament_unload_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CUT_FILAMENT]);
        m_filament_unload_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PULL_CURR_FILAMENT]);
    }


    if (m_ams_model == AMSModel::AMS_LITE || m_ext_model == AMSModel::AMS_LITE) {
        m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_HEAT_NOZZLE]);
        m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CHECK_POSITION]);
        m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CUT_FILAMENT]);
        m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PULL_CURR_FILAMENT]);
        m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PUSH_NEW_FILAMENT]);
        m_filament_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PURGE_OLD_FILAMENT]);

        m_filament_vt_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_HEAT_NOZZLE]);
        m_filament_vt_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CHECK_POSITION]);
        m_filament_vt_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CUT_FILAMENT]);
        m_filament_vt_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PULL_CURR_FILAMENT]);
        m_filament_vt_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PUSH_NEW_FILAMENT]);
        m_filament_vt_load_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PURGE_OLD_FILAMENT]);

        m_filament_unload_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_HEAT_NOZZLE]);
        m_filament_unload_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CHECK_POSITION]);
        m_filament_unload_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_CUT_FILAMENT]);
        m_filament_unload_steps->AppendItem(FILAMENT_CHANGE_STEP_STRING[FilamentStep::STEP_PULL_CURR_FILAMENT]);
    }

    Layout();
    Fit();
}


void FilamentLoad::show_nofilament_mode(bool show)
{
    m_filament_load_steps->DeleteAllItems();
    m_filament_unload_steps->DeleteAllItems();
    m_filament_vt_load_steps->DeleteAllItems();
    m_filament_load_steps->Idle();
    m_filament_unload_steps->Idle();
    m_filament_vt_load_steps->Idle();
    this->Layout();
    Refresh();
    /*if (!show)
    {
        m_filament_load_steps->Idle();
        m_filament_unload_steps->Idle();
        m_filament_vt_load_steps->Idle();
    }
    else {
        this->Show();
        this->Layout();
    }*/
}

void FilamentLoad::set_min_size(const wxSize& minSize) {
    this->SetMinSize(minSize);
    m_filament_load_steps->SetMinSize(minSize);
    m_filament_unload_steps->SetMinSize(minSize);
    m_filament_vt_load_steps->SetMinSize(minSize);
}

void FilamentLoad::set_max_size(const wxSize& minSize) {
    this->SetMaxSize(minSize);
    m_filament_load_steps->SetMaxSize(minSize);
    m_filament_unload_steps->SetMaxSize(minSize);
    m_filament_vt_load_steps->SetMaxSize(minSize);
}

void FilamentLoad::set_background_color(const wxColour& colour) {
    m_filament_load_steps->SetBackgroundColour(colour);
    m_filament_unload_steps->SetBackgroundColour(colour);
    m_filament_vt_load_steps->SetBackgroundColour(colour);
}

}} // namespace Slic3r::GUI