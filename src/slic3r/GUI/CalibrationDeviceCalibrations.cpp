#include "CalibrationBuiltins.hpp"

#include "Calibration.hpp"
#include "CalibrationInterface.hpp"
#include "CalibrationRegistry.hpp"
#include "ExtrusionCalibration.hpp"

#include <string_view>

#include <wx/defs.h>
#include <wx/dialog.h>

namespace Slic3r { namespace GUI {

std::string_view HardwareDeviceCalibration::id() const
{
    return kBuiltinCalibrationIdDeviceHardware;
}

std::string_view HardwareDeviceCalibration::provider() const
{
    return kBuiltinCalibrationProvider;
}

wxDialog* HardwareDeviceCalibration::create_dialog(wxWindow* parent) const
{
    (void) parent;
    return new CalibrationDialog();
}

void HardwareDeviceCalibration::update_dialog(wxDialog& dialog, MachineObject* machine) const
{
    auto* calibration = dynamic_cast<CalibrationDialog*>(&dialog);
    if (calibration == nullptr)
        return;
    calibration->update_machine_obj(machine);
    calibration->update_cali(machine);
}

bool HardwareDeviceCalibration::show_dialog(wxDialog& dialog, MachineObject* machine, const AmsCalibrationContext* ams) const
{
    (void) machine;
    (void) ams;
    auto* calibration = dynamic_cast<CalibrationDialog*>(&dialog);
    if (calibration == nullptr)
        return false;
    calibration->ShowModal();
    return true;
}

std::string_view ExtrusionDeviceCalibration::id() const
{
    return kBuiltinCalibrationIdDeviceExtrusion;
}

std::string_view ExtrusionDeviceCalibration::provider() const
{
    return kBuiltinCalibrationProvider;
}

wxDialog* ExtrusionDeviceCalibration::create_dialog(wxWindow* parent) const
{
    return new ExtrusionCalibration(parent, wxID_ANY);
}

void ExtrusionDeviceCalibration::update_dialog(wxDialog& dialog, MachineObject* machine) const
{
    auto* calibration = dynamic_cast<ExtrusionCalibration*>(&dialog);
    if (calibration == nullptr)
        return;
    calibration->update_machine_obj(machine);
    calibration->update();
}

bool ExtrusionDeviceCalibration::show_dialog(wxDialog& dialog, MachineObject* machine, const AmsCalibrationContext* ams) const
{
    auto* calibration = dynamic_cast<ExtrusionCalibration*>(&dialog);
    if (calibration == nullptr || machine == nullptr || ams == nullptr)
        return false;
    calibration->obj      = machine;
    calibration->ams_id   = ams->ams_id;
    calibration->tray_id  = ams->tray_id;
    if (ams->ams_filament_id.has_value())
        calibration->ams_filament_id = *ams->ams_filament_id;
    try {
        calibration->SetPosition(ams->screen_position);
        calibration->Popup();
    } catch (...) {
        return false;
    }
    return true;
}

}} // namespace Slic3r::GUI
