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

}

void FilamentLoad::SetIdle()
{
    m_filament_load_steps->Idle();
    m_filament_unload_steps->Idle();
    m_filament_vt_load_steps->Idle();
    if (IsShown()) {Hide(); }
}

bool FilamentLoad::SetOpcpStep(int sub, FilamentStepType f_type)
{
    if (sub < 0x02 || sub > 0x09) {
        SetIdle();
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
    case 0x02: return _L("Heat the nozzle");
    case 0x03: return _L("Cut filament");
    case 0x04: return _L("Pull back the current filament");
    case 0x05: return _L("Push new filament into extruder");
    case 0x06: return _L("Confirm extruded");
    case 0x07: return _L("Purge old filament");
    case 0x08: return _L("Check filament location");
    default: return wxString();
    }
}

void FilamentLoad::SetupSteps(MachineObject* obj_, bool has_fila_to_switch)
{
    m_filament_load_steps->DeleteAllItems();
    m_filament_unload_steps->DeleteAllItems();
    m_filament_vt_load_steps->DeleteAllItems();

    // Without ams.cfs, the usual steps of each kind of change, by OPCP's codes (OPCP 04, Filament change
    // progress), in the order they run: a load from a box into a tool that holds filament, one into an
    // empty tool, a load from a spool holder, and an unload.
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