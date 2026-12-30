#include "CalibrationBuiltins.hpp"

#include "Calibration.hpp"
#include "CalibrationInterface.hpp"
#include "CalibrationRegistry.hpp"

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

}} // namespace Slic3r::GUI
