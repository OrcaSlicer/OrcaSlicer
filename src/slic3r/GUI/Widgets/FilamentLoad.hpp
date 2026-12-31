#ifndef slic3r_GUI_FILAMENTLOAD_hpp_
#define slic3r_GUI_FILAMENTLOAD_hpp_

#include "../wxExtensions.hpp"
#include "StaticBox.hpp"
#include "StepCtrl.hpp"
#include "AMSControl.hpp"
#include "../DeviceManager.hpp"
#include "slic3r/GUI/Event.hpp"
#include "slic3r/GUI/AmsMappingPopup.hpp"
#include <wx/anybutton.h>
#include <wx/checklst.h>
#include <wx/gdicmn.h>
#include "slic3r/GUI/Widgets/AMSItem.hpp"
#include "slic3r/GUI/DeviceCore/DevDefs.h"
#include <wx/colour.h>
#include <wx/simplebook.h>
#include <wx/hyperlink.h>
#include <wx/animate.h>
#include <wx/dynarray.h>
#include <wx/string.h>


namespace Slic3r {  namespace GUI {

 //  The filament load panel
 // (1) Load from empty, empty -> filled
 // (2) Switch filament, fila_A -> fila_B*/
class FilamentLoad : public wxSimplebook
{
public:
    FilamentLoad(wxWindow* parent, wxWindowID id = wxID_ANY, const wxPoint& pos = wxDefaultPosition, const wxSize& size = wxDefaultSize);

protected:
    ::FilamentStepIndicator* m_filament_load_steps = { nullptr };
    ::FilamentStepIndicator* m_filament_unload_steps = { nullptr };
    ::FilamentStepIndicator* m_filament_vt_load_steps = { nullptr };
    bool is_extrusion = false;


public:
    AMSModel m_is_none_ams_mode{ AMSModel::AMS_LITE };

    // Hides the panel, with no step selected.
    void SetIdle();
    void ShowFilamentTip(bool hasams = true);

    // Lists the printer's steps, from its ams.cfs or, while it sends none, the steps each kind of
    // change runs, labelled with their OPCP meanings.
    void SetupSteps(MachineObject* obj_, bool has_fila_to_switch);
    // Shows the step an OPCP printer's ams_status sub names, on the page of the change that runs:
    // 0x09 keeps the step shown last, and anything but 0x02 to 0x09 is no step, which hides the panel
    // and returns false (OPCP 04, Filament change progress).
    bool SetOpcpStep(int sub, FilamentStepType f_type);

    void show_nofilament_mode(bool show);
    void SetExt(bool ext) { is_extrusion = ext; };

    void set_min_size(const wxSize& minSize);
    void set_max_size(const wxSize& maxSize);
    void set_background_color(const wxColour& colour);

private:
    // The label of the step an OPCP sub code names; empty for a code that names none.
    wxString OpcpStepLabel(int sub);
};

}}



#endif // !slic3r_GUI_filamentload_hpp_