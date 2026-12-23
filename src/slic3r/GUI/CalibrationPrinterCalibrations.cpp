#include "CalibrationBuiltins.hpp"

#include "CalibrationRegistry.hpp"
#include "CalibrationWizard.hpp"
#include "HostedCalibrationPage.hpp"

#include <string_view>

namespace Slic3r { namespace GUI {

std::string_view PressureAdvancePrinterCalibration::id() const
{
    return "orca.calibration.printer.pressure_advance";
}

std::string_view PressureAdvancePrinterCalibration::provider() const
{
    return kBuiltinCalibrationProvider;
}

HostedCalibrationPage* PressureAdvancePrinterCalibration::create_page(wxWindow* parent) const
{
    return new PressureAdvanceWizard(parent);
}

std::string_view FlowRatePrinterCalibration::id() const
{
    return "orca.calibration.printer.flow_rate";
}

std::string_view FlowRatePrinterCalibration::provider() const
{
    return kBuiltinCalibrationProvider;
}

HostedCalibrationPage* FlowRatePrinterCalibration::create_page(wxWindow* parent) const
{
    return new FlowRateWizard(parent);
}

}} // namespace Slic3r::GUI
