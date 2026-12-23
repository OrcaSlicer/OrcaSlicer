#include "CalibrationBuiltins.hpp"

#include "CalibrationInterface.hpp"
#include "CalibrationRegistry.hpp"
#include "I18N.hpp"

#include <cassert>
#include <memory>
#include <string>
#include <utility>

namespace Slic3r { namespace GUI {

CalibrationRegistry make_builtin_calibration_registry()
{
    CalibrationRegistry registry;

    const auto add = [&registry](CalibrationEntry entry) {
        // Built-ins are hand-maintained: a duplicate id is a programming error, and the registry's
        // refusal keeps the first registration visible instead of replacing it.
        const bool added = registry.add(std::move(entry));
        assert(added && "duplicate calibration registry entry");
        (void) added;
    };

    const auto add_wizard = [&add](std::shared_ptr<BuiltinCalibration> calibration, const char* menu_label, const char* tooltip,
                                   const char* menubar_tooltip, const char* submenu, CalibrationSessionLifetime lifetime) {
        // The entry owns its metadata; the built-in labels are static, but the registry does not rely
        // on that.
        const auto own = [](const char* text) { return text != nullptr ? std::string(text) : std::string(); };

        CalibrationEntry entry;
        entry.menu_label      = own(menu_label);
        entry.tooltip         = own(tooltip);
        entry.menubar_tooltip = own(menubar_tooltip);
        entry.submenu         = own(submenu);
        entry.lifetime        = lifetime;
        entry.workflow        = std::move(calibration);
        add(std::move(entry));
    };

    // Menu order, shared by the top bar and the native menu bar. The two UIs are populated from this
    // list, so a reorder here reorders both.
    add_wizard(std::make_shared<CalibTempTower>(), L("Temperature"), L("Temperature Calibration"), L("Temperature"), nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibMaxVolSpeed>(), L("Max flowrate"), L("Max flowrate"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibPressureAdvanceTest>(), L("Pressure advance"), L("Pressure advance"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibFlowRate>(), L("Flow ratio"), L("Flow Rate Calibration"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibRetraction>(), L("Retraction"), L("Retraction"), nullptr, nullptr,
               CalibrationSessionLifetime::Cached);
    add_wizard(std::make_shared<CalibCornering>(), L("Cornering"), L("Cornering calibration"), nullptr, nullptr,
               CalibrationSessionLifetime::Fresh);
    add_wizard(std::make_shared<CalibInputShapingFreq>(), L("Input Shaping Frequency"), L("Input Shaping Frequency"), nullptr,
               L("Input Shaping"), CalibrationSessionLifetime::Fresh);
    add_wizard(std::make_shared<CalibInputShapingDamp>(), L("Input Shaping Damping/zeta factor"),
               L("Input Shaping Damping/zeta factor"), nullptr, L("Input Shaping"), CalibrationSessionLifetime::Fresh);
    add_wizard(std::make_shared<CalibVFA>(), L("VFA"), L("VFA"), nullptr, nullptr, CalibrationSessionLifetime::Cached);

    // Printer-connected wizard pages hosted by CalibrationPanel, in the panel's original page order.
    // They are not menu items; panel construction is their launch path.
    const auto add_printer = [&add](std::shared_ptr<const PrinterCalibration> printer_calibration, const char* panel_label) {
        CalibrationEntry entry;
        entry.panel_label = panel_label != nullptr ? panel_label : "";
        entry.workflow    = std::move(printer_calibration);
        add(std::move(entry));
    };
    add_printer(std::make_shared<PressureAdvancePrinterCalibration>(), L("Flow Dynamics"));
    add_printer(std::make_shared<FlowRatePrinterCalibration>(), L("Flow ratio"));

    // Printer-connected modal dialogs cached by StatusPanel, after the hosted pages.
    const auto add_device = [&add](std::shared_ptr<DeviceCalibration> device_calibration) {
        CalibrationEntry entry;
        entry.lifetime = CalibrationSessionLifetime::Cached;
        entry.workflow = std::move(device_calibration);
        add(std::move(entry));
    };
    add_device(std::make_shared<HardwareDeviceCalibration>());
    add_device(std::make_shared<ExtrusionDeviceCalibration>());

    return registry;
}

}} // namespace Slic3r::GUI
