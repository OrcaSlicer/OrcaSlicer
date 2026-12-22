#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <libslic3r/calib.hpp>
#include <cstddef>
#include <libslic3r/Config.hpp>
#include <ios>
#include <pybind11/cast.h>
#include <pybind11/eval.h>
#include <pybind11/gil.h>
#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <exception>
#include <fstream>
#include <limits>
#include <optional>
#include <set>
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <slic3r/GUI/CalibrationRegistry.hpp>
#include <slic3r/GUI/CalibrationWizard.hpp>
#include <slic3r/GUI/DeviceCore/DevFilaSystem.h>
#include <slic3r/GUI/DeviceManager.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <slic3r/GUI/Operations/PluginOps.hpp>
#include <slic3r/GUI/PluginCalibrationBridge.hpp>
#include <slic3r/GUI/PrinterCalibrationPluginWizard.hpp>
#include <slic3r/GUI/Widgets/WebHosting.hpp>
#include <stdexcept>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <wx/app.h>
#include <wx/dialog.h>
#include <wx/init.h>
#include <wx/uri.h>

#include "catch2/matchers/catch_matchers.hpp"
#include "catch2/matchers/catch_matchers_string.hpp"
#include "catch2/catch_message.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/plugin/PluginJsonPy.hpp"
#include "slic3r/plugin/PythonInterpreter.hpp"
#include "slic3r/plugin/PythonPluginBridge.hpp"
#include "slic3r/plugin/PythonPluginInterface.hpp"
#include "slic3r/plugin/PluginManager.hpp"
#include "slic3r/plugin/pluginTypes/calibration/CalibrationPluginCapability.hpp"
#include "slic3r/plugin/pluginTypes/calibration/CalibrationPluginParameters.hpp"

#include "calibration_plugin_test_utils.hpp"
#include "plugin_test_utils.hpp"

namespace py = pybind11;
using namespace Slic3r;
using json = nlohmann::json;

namespace {

using TestCalibrationPlugins::ScopedPluginCalibrationEntries;
using TestCalibrationPlugins::ScopedPluginManager;

py::module_ import_orca_module()
{
    (void) PythonPluginBridge::instance();
    return py::module_::import("orca");
}

std::string make_calibration_plugin_source() { return TestCalibrationPlugins::calibration_plugin_source(); }

bool load_and_wait(PluginManager& manager, const std::string& plugin_key, std::string& error)
{
    return TestCalibrationPlugins::load_plugin_and_wait(manager, plugin_key, error);
}

bool has_display()
{
#if defined(__linux__)
    return std::getenv("DISPLAY") != nullptr || std::getenv("WAYLAND_DISPLAY") != nullptr;
#else
    return true;
#endif
}

std::unique_ptr<GUI::PrinterCalibrationPluginWizard> make_plugin_wizard(const GUI::CalibrationEntryHandle& entry,
                                                                         wxWindow* parent)
{
    if (!entry || !entry->printer_calibration)
        return nullptr;
    GUI::CalibrationWizard* page = entry->printer_calibration->create_page(parent);
    auto*                   wizard = dynamic_cast<GUI::PrinterCalibrationPluginWizard*>(page);
    if (wizard == nullptr) {
        delete page;
        return nullptr;
    }
    return std::unique_ptr<GUI::PrinterCalibrationPluginWizard>(wizard);
}

} // namespace

TEST_CASE("Calibration capability-type strings describe the new plugin type", "[PluginCalibration]")
{
    CHECK(plugin_capability_type_to_string(PluginCapabilityType::Calibration) == "calibration");
    CHECK(plugin_capability_type_display_name(PluginCapabilityType::Calibration) == "Calibration");
    CHECK(plugin_capability_type_from_string("calibration") == PluginCapabilityType::Calibration);
    CHECK(plugin_capability_type_from_string("CALIBRATION") == PluginCapabilityType::Calibration);
    CHECK(plugin_capability_type_from_string("not-calibration") == PluginCapabilityType::Unknown);
}

TEST_CASE("Calibration parameters round-trip through the plugin JSON shape", "[PluginCalibration]")
{
    Calib_Params source;
    source.filament_id         = 1;
    source.extruder_id         = 2;
    source.start               = 0.02;
    source.end                 = 0.08;
    source.step                = 0.005;
    source.print_numbers       = true;
    source.freqStartX          = 20.0;
    source.freqEndX            = 90.0;
    source.freqStartY          = 30.0;
    source.freqEndY            = 100.0;
    source.test_model          = 3;
    source.shaper_type         = "mzv";
    source.accelerations       = {1000.0, 2000.0};
    source.speeds              = {100.0, 200.0};
    source.vfa_layer_height    = 0.16;
    source.nozzle_based_resize = false;
    source.is_linear           = true;
    source.pass                = 2;
    source.pattern             = ipMonotonic;
    source.mode                = CalibMode::Calib_PA_Pattern;

    const json document = calibration_params_to_json(source);
    Calib_Params parsed;
    std::string error;
    REQUIRE(calibration_params_from_json(document, parsed, error));
    CHECK(error.empty());
    CHECK(parsed.filament_id == source.filament_id);
    CHECK(parsed.extruder_id == source.extruder_id);
    CHECK_THAT(parsed.start, Catch::Matchers::WithinAbs(source.start, 1e-9));
    CHECK_THAT(parsed.end, Catch::Matchers::WithinAbs(source.end, 1e-9));
    CHECK_THAT(parsed.step, Catch::Matchers::WithinAbs(source.step, 1e-9));
    CHECK(parsed.print_numbers == source.print_numbers);
    CHECK_THAT(parsed.freqStartX, Catch::Matchers::WithinAbs(source.freqStartX, 1e-9));
    CHECK_THAT(parsed.freqEndX, Catch::Matchers::WithinAbs(source.freqEndX, 1e-9));
    CHECK_THAT(parsed.freqStartY, Catch::Matchers::WithinAbs(source.freqStartY, 1e-9));
    CHECK_THAT(parsed.freqEndY, Catch::Matchers::WithinAbs(source.freqEndY, 1e-9));
    CHECK(parsed.test_model == source.test_model);
    CHECK(parsed.shaper_type == source.shaper_type);
    REQUIRE(parsed.accelerations.size() == source.accelerations.size());
    REQUIRE(parsed.speeds.size() == source.speeds.size());
    for (size_t i = 0; i < source.accelerations.size(); ++i)
        CHECK_THAT(parsed.accelerations[i], Catch::Matchers::WithinAbs(source.accelerations[i], 1e-9));
    for (size_t i = 0; i < source.speeds.size(); ++i)
        CHECK_THAT(parsed.speeds[i], Catch::Matchers::WithinAbs(source.speeds[i], 1e-9));
    CHECK_THAT(parsed.vfa_layer_height, Catch::Matchers::WithinAbs(source.vfa_layer_height, 1e-9));
    CHECK(parsed.nozzle_based_resize == source.nozzle_based_resize);
    CHECK(parsed.is_linear == source.is_linear);
    CHECK(parsed.pass == source.pass);
    CHECK(parsed.pattern == source.pattern);
    CHECK(parsed.mode == source.mode);

    // The dialog sends only what it changed; the host overlays those members on its defaults.
    Calib_Params overlaid = source;
    REQUIRE(calibration_params_from_json({{"start", 200.0}, {"end", 180.0}}, overlaid, error));
    CHECK_THAT(overlaid.start, Catch::Matchers::WithinAbs(200.0, 1e-9));
    CHECK_THAT(overlaid.end, Catch::Matchers::WithinAbs(180.0, 1e-9));
    CHECK_THAT(overlaid.step, Catch::Matchers::WithinAbs(source.step, 1e-9));
    CHECK(overlaid.mode == source.mode);

    CHECK_FALSE(calibration_params_from_json({{"unknown", 1.0}}, parsed, error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(calibration_params_from_json({{"start", 1.0e10}}, parsed, error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(calibration_params_from_json({{"mode", "no_such_mode"}}, parsed, error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(calibration_params_from_json({{"pattern", "no_such_pattern"}}, parsed, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("A calibration host is usable only on the thread that owns its preparation", "[PluginCalibration]")
{
    CalibrationHost host(0, GUI::Ops::Prompts::Skip, CalibrationRunContext{});
    std::exception_ptr child_failure;
    std::thread child([&] {
        try {
            (void) host.error();
        } catch (...) {
            child_failure = std::current_exception();
        }
    });
    child.join();

    REQUIRE(child_failure);
    try {
        std::rethrow_exception(child_failure);
    } catch (const std::runtime_error& error) {
        CHECK(std::string(error.what()).find("preparation thread") != std::string::npos);
    }
}

TEST_CASE("Built-in host preparation validates parameters before replacing the project", "[PluginCalibration]")
{
    const DynamicPrintConfig printer;
    std::string error;

    Calib_Params retraction;
    retraction.start = 0.0;
    retraction.end   = 2.0;
    retraction.step  = 0.1;
    CHECK(validate_builtin_calibration_params(retraction, CalibMode::Calib_Retraction_tower, printer, 1, 1, error));
    CHECK(error.empty());

    retraction.step = 0.0;
    CHECK_FALSE(validate_builtin_calibration_params(retraction, CalibMode::Calib_Retraction_tower, printer, 1, 1, error));
    CHECK_FALSE(error.empty());

    retraction.step  = 0.1;
    retraction.start = std::numeric_limits<double>::quiet_NaN();
    CHECK_FALSE(validate_builtin_calibration_params(retraction, CalibMode::Calib_Retraction_tower, printer, 1, 1, error));

    Calib_Params temperature;
    temperature.start = 230.0;
    temperature.end   = 190.0;
    temperature.step  = 5.0;
    CHECK(validate_builtin_calibration_params(temperature, CalibMode::Calib_Temp_Tower, printer, 1, 1, error));
    temperature.end = 230.0;
    CHECK_FALSE(validate_builtin_calibration_params(temperature, CalibMode::Calib_Temp_Tower, printer, 1, 1, error));

    Calib_Params flow;
    flow.start = 0.9;
    flow.end   = 1.1;
    flow.step  = 0.01;
    flow.pass  = 1;
    CHECK(validate_builtin_calibration_params(flow, CalibMode::Calib_Flow_Rate, printer, 1, 1, error));
    flow.pass = 3;
    CHECK_FALSE(validate_builtin_calibration_params(flow, CalibMode::Calib_Flow_Rate, printer, 1, 1, error));

    Calib_Params slots;
    slots.start       = 0.0;
    slots.end         = 2.0;
    slots.step        = 0.1;
    slots.filament_id = 1;
    CHECK_FALSE(validate_builtin_calibration_params(slots, CalibMode::Calib_Retraction_tower, printer, 1, 1, error));
    slots.filament_id = 0;
    slots.extruder_id = 1;
    CHECK_FALSE(validate_builtin_calibration_params(slots, CalibMode::Calib_Retraction_tower, printer, 1, 1, error));
    slots.extruder_id = 0;
    CHECK(validate_builtin_calibration_params(slots, CalibMode::Calib_Retraction_tower, printer, 0, 0, error));

    slots.accelerations = {std::numeric_limits<double>::infinity()};
    CHECK_FALSE(validate_builtin_calibration_params(slots, CalibMode::Calib_Retraction_tower, printer, 1, 1, error));

    DynamicPrintConfig belt_printer;
    belt_printer.set_key_value("belt_printer", new ConfigOptionBool(true));
    Calib_Params pa_line;
    pa_line.start = 0.0;
    pa_line.end   = 0.1;
    pa_line.step  = 0.002;
    CHECK_FALSE(validate_builtin_calibration_params(pa_line, CalibMode::Calib_PA_Line, belt_printer, 1, 1, error));

    CHECK_FALSE(validate_builtin_calibration_params(slots, CalibMode::Calib_None, printer, 1, 1, error));
}

TEST_CASE("CalibrationCapabilityBase exposes CalibParams, host operations and its C++ hooks", "[PluginCalibration][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    py::module_ orca = import_orca_module();
    REQUIRE(py::hasattr(orca, "calibration"));
    py::object calibration = orca.attr("calibration");
    REQUIRE(py::hasattr(calibration, "CalibrationCapabilityBase"));
    REQUIRE(py::hasattr(calibration, "CalibParams"));
    REQUIRE(py::hasattr(calibration, "CalibrationHost"));

    py::object host_class = calibration.attr("CalibrationHost");
    CHECK(py::hasattr(host_class, "new_project"));
    CHECK(py::hasattr(host_class, "add_model"));
    CHECK(py::hasattr(host_class, "temperature"));
    CHECK(py::hasattr(host_class, "flow_ratio"));
    CHECK(py::hasattr(host_class, "pressure_advance"));
    CHECK(py::hasattr(host_class, "error"));

    py::dict globals;
    globals["orca"] = orca;
    py::exec(R"(
class Probe(orca.calibration.CalibrationCapabilityBase):
    def get_name(self):
        return "probe"

    def get_label(self):
        return "Probe calibration"

    def get_default_params(self):
        params = orca.calibration.CalibParams()
        params.start = 220.0
        params.end = 190.0
        params.step = 5.0
        params.mode = "temperature"
        params.pattern = "monotonic"
        params.flow_pass = 2
        return params

    def check_params(self, params):
        return "" if params.start > params.end else "start must be above end"

    def get_ui(self):
        return "<html>probe</html>"

    def prepare(self, params, host):
        return host.temperature(params)

_probe = Probe()
)",
             globals);

    auto capability = globals["_probe"].cast<std::shared_ptr<CalibrationPluginCapability>>();
    REQUIRE(capability);
    capability->set_audit_plugin_key("probe_plugin");
    capability->set_resolved_identity("probe", PluginCapabilityType::Calibration);

    CHECK(capability->get_type() == PluginCapabilityType::Calibration);
    CHECK(capability->id() == "plugin:probe_plugin/probe");
    CHECK(capability->provider() == "probe_plugin");
    CHECK(capability->label() == "Probe calibration");
    CHECK(capability->ui_html() == "<html>probe</html>");
    CHECK_FALSE(capability->supports_mode(CalibMode::Calib_Temp_Tower));

    const Calib_Params defaults = capability->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false);
    CHECK_THAT(defaults.start, Catch::Matchers::WithinAbs(220.0, 1e-9));
    CHECK_THAT(defaults.end, Catch::Matchers::WithinAbs(190.0, 1e-9));
    CHECK_THAT(defaults.step, Catch::Matchers::WithinAbs(5.0, 1e-9));
    CHECK(defaults.mode == CalibMode::Calib_Temp_Tower);
    CHECK(defaults.pattern == ipMonotonic);
    CHECK(defaults.pass == 2);
    CHECK(capability->check_message(defaults).empty());
    CHECK(capability->check(defaults, DynamicPrintConfig{}) == CalibParamsError::None);

    Calib_Params reversed = defaults;
    reversed.end          = 230.0;
    CHECK(capability->check_message(reversed) == "start must be above end");
    CHECK(capability->check(reversed, DynamicPrintConfig{}) == CalibParamsError::Range);
}

TEST_CASE("A calibration capability's identity follows its plugin key", "[PluginCalibration][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    py::module_ orca = import_orca_module();
    py::dict    globals;
    globals["orca"] = orca;
    py::exec(R"(
class IdentityProbe(orca.calibration.CalibrationCapabilityBase):
    def get_name(self):
        return "identity_probe"

    def get_label(self):
        return "Identity probe"

    def get_default_params(self):
        return orca.calibration.CalibParams()

    def get_ui(self):
        return "<html>probe</html>"

    def prepare(self, params, host):
        return host.temperature(params)

_identity_probe = IdentityProbe()
)",
             globals);

    auto capability = globals["_identity_probe"].cast<std::shared_ptr<CalibrationPluginCapability>>();
    REQUIRE(capability);

    capability->set_audit_plugin_key("probe_plugin");
    capability->set_resolved_identity("identity_probe", PluginCapabilityType::Calibration);
    CHECK(capability->id() == "plugin:probe_plugin/identity_probe");
    CHECK(capability->provider() == "probe_plugin");

    capability->set_audit_plugin_key("renamed_plugin");
    CHECK(capability->id() == "plugin:renamed_plugin/identity_probe");
    CHECK(capability->provider() == "renamed_plugin");
}

TEST_CASE("PrinterCalibrationCapabilityBase exposes its contract, identity, config and message bridge",
          "[PluginCalibration][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    py::module_ orca       = import_orca_module();
    py::object   calibration = orca.attr("calibration");
    REQUIRE(py::hasattr(calibration, "PrinterCalibrationCapabilityBase"));
    py::object base = calibration.attr("PrinterCalibrationCapabilityBase");
    CHECK(py::hasattr(base, "get_type"));
    CHECK(py::hasattr(base, "get_label"));
    CHECK(py::hasattr(base, "get_ui"));
    CHECK(py::hasattr(base, "on_message"));
    CHECK(py::hasattr(base, "get_config"));
    CHECK(py::hasattr(base, "save_config"));
    CHECK(py::hasattr(base, "get_default_config"));

    py::dict globals;
    globals["orca"] = orca;
    py::exec(R"(
calls = []

class PrinterProbe(orca.calibration.PrinterCalibrationCapabilityBase):
    def get_name(self):
        return "printer_probe"

    def get_label(self):
        return "Printer probe"

    def get_ui(self):
        return "<html>printer probe</html>"

    def get_default_config(self):
        return {"mode": "fast"}

    def has_config_ui(self):
        return True

    def get_config_ui(self):
        return "<p>config</p>"

    def on_message(self, message, printer):
        calls.append(message)
        return {"echo": message, "printer": printer, "tuple": (1, True, None)}

_printer_probe = PrinterProbe()
)",
             globals);
    // Retain the Python instance for the whole test; the C++ shared_ptr cast does not keep the
    // Python subclass wrapper alive by itself.
    py::object python_probe = globals["_printer_probe"];

    auto capability = python_probe.cast<std::shared_ptr<PrinterCalibrationPluginCapability>>();
    REQUIRE(capability);
    capability->set_audit_plugin_key("printer_probe_plugin");
    capability->set_resolved_identity("printer_probe", PluginCapabilityType::Calibration);

    CHECK(capability->get_type() == PluginCapabilityType::Calibration);
    CHECK(capability->type() == PluginCapabilityType::Calibration);
    CHECK(capability->id() == "plugin:printer_probe_plugin/printer_probe");
    CHECK(capability->provider() == "printer_probe_plugin");
    CHECK(capability->label() == "Printer probe");
    CHECK(capability->ui_html() == "<html>printer probe</html>");
    CHECK(python_probe.attr("get_type")().cast<PluginCapabilityType>() == PluginCapabilityType::Calibration);

    CHECK(capability->has_config_ui());
    CHECK(capability->get_config_ui() == "<p>config</p>");
    CHECK(capability->get_default_config() == json{{"mode", "fast"}});
    {
        ScopedDataDir config_dir("printer-calibration-config");
        PluginManager::instance().get_config().load();
        CHECK(json::parse(python_probe.attr("get_config")().cast<std::string>()) == json::object());
        REQUIRE(python_probe.attr("save_config")(json{{"k", 1}}.dump()).cast<bool>());
        CHECK(json::parse(python_probe.attr("get_config")().cast<std::string>()) == json{{"k", 1}});
    }

    const json message = {{"cmd", "ping"}, {"numbers", {1, 2}}, {"flag", true}, {"nothing", nullptr}};
    const json printer = {{"connected", true}, {"temperatures", {{"bed", {{"current", 60}, {"target", 60}}}}}};
    json       response;
    std::string error;
    REQUIRE(capability->handle_message(message, printer, response, error));
    CHECK(error.empty());
    CHECK(response.at("echo") == message);
    CHECK(response.at("printer") == printer);
    CHECK(response.at("tuple") == json::array({json(1), json(true), json(nullptr)}));
    CHECK(globals["calls"].cast<py::list>().size() == 1);
    CHECK(py_to_json(globals["calls"].cast<py::list>()[0]) == message);

    // The optional on_message override defaults to returning None, which is a successful null reply.
    py::exec(R"(
class DefaultMessage(orca.calibration.PrinterCalibrationCapabilityBase):
    def get_name(self):
        return "default_printer"

    def get_label(self):
        return ""

    def get_ui(self):
        return "<html>default</html>"

_default_message = DefaultMessage()
)",
             globals);
    py::object default_object = globals["_default_message"];
    auto       default_capability = default_object.cast<std::shared_ptr<PrinterCalibrationPluginCapability>>();
    REQUIRE(default_capability);
    default_capability->set_audit_plugin_key("printer_probe_plugin");
    default_capability->set_resolved_identity("default_printer", PluginCapabilityType::Calibration);
    CHECK(default_capability->label() == "default_printer");
    response = 42;
    error    = "old";
    REQUIRE(default_capability->handle_message(message, printer, response, error));
    CHECK(error.empty());
    CHECK(response.is_null());
}

TEST_CASE("Printer calibration label and UI hooks fall back on empty, missing, failing or oversized values",
          "[PluginCalibration][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    py::module_ orca = import_orca_module();
    py::dict    globals;
    globals["orca"] = orca;
    py::exec(R"(
class MissingHooks(orca.calibration.PrinterCalibrationCapabilityBase):
    def get_name(self):
        return "missing_hooks"

class RaisingHooks(orca.calibration.PrinterCalibrationCapabilityBase):
    def get_name(self):
        return "raising_hooks"

    def get_label(self):
        raise RuntimeError("label failed")

    def get_ui(self):
        raise RuntimeError("ui failed")

class OversizedUi(orca.calibration.PrinterCalibrationCapabilityBase):
    def get_name(self):
        return "oversized_ui"

    def get_label(self):
        return "Oversized UI"

    def get_ui(self):
        return "x" * (1024 * 1024 + 1)

class ExactUi(orca.calibration.PrinterCalibrationCapabilityBase):
    def get_name(self):
        return "exact_ui"

    def get_label(self):
        return "Exact UI"

    def get_ui(self):
        return "x" * (1024 * 1024)

_missing = MissingHooks()
_raising = RaisingHooks()
_oversized = OversizedUi()
_exact = ExactUi()
)",
             globals);

    auto stamped = [&](const char* key) {
        py::object python_object = globals[key];
        auto       capability    = python_object.cast<std::shared_ptr<PrinterCalibrationPluginCapability>>();
        REQUIRE(capability);
        capability->set_audit_plugin_key("printer_probe_plugin");
        capability->set_resolved_identity(std::string(python_object.attr("get_name")().cast<std::string>()),
                                          PluginCapabilityType::Calibration);
        return std::make_pair(std::move(python_object), capability);
    };

    auto missing = stamped("_missing");
    CHECK(missing.second->label() == "missing_hooks");
    CHECK(missing.second->ui_html().empty());

    auto raising = stamped("_raising");
    CHECK(raising.second->label() == "raising_hooks");
    CHECK(raising.second->ui_html().empty());

    auto oversized = stamped("_oversized");
    CHECK(oversized.second->label() == "Oversized UI");
    CHECK(oversized.second->ui_html().empty());

    auto exact = stamped("_exact");
    CHECK(exact.second->ui_html().size() == GUI::kPrinterCalibrationMaxUiBytes);
    CHECK(GUI::kPrinterCalibrationMaxUiBytes == 1024 * 1024);
}

TEST_CASE("Printer calibration message dispatch bounds size and depth and converts JSON values",
          "[PluginCalibration][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    py::gil_scoped_acquire gil;

    py::module_ orca = import_orca_module();
    py::dict    globals;
    globals["orca"] = orca;
    py::exec(R"(
calls = []

class BoundedMessage(orca.calibration.PrinterCalibrationCapabilityBase):
    def get_name(self):
        return "bounded_printer"

    def get_label(self):
        return "Bounded printer"

    def get_ui(self):
        return "<html>bounded</html>"

    def on_message(self, message, printer):
        calls.append(message)
        if isinstance(message, dict):
            case = message.get("case")
            if case == "big_response":
                return {"blob": "b" * (1024 * 1024)}
            if case == "cycle":
                cycle = []
                cycle.append(cycle)
                return cycle
            if case == "unsupported":
                return object()
            if case == "set":
                return {1, 2}
            if case == "non_string_key":
                return {1: "one"}
            if case == "nested_unsupported":
                return {"list": [object()]}
            if case == "nan_response":
                return float("nan")
            if case == "inf_response":
                return {"value": float("inf")}
            if case == "neg_inf_response":
                return [float("-inf")]
            if case == "many_zeros":
                return [0] * 50000
            if case == "many_zeros_over":
                return [0] * 1100000
            if case == "all_types":
                return {"int": 1, "float": 1.5, "bool": True, "str": "text",
                        "bytes": b"raw", "list": [1, "two"], "tuple": (3, False),
                        "none": None}
            if case == "raise":
                raise RuntimeError("probe failure")
        return message

_bounded = BoundedMessage()
)",
             globals);
    py::object python_probe = globals["_bounded"];
    auto       capability = python_probe.cast<std::shared_ptr<PrinterCalibrationPluginCapability>>();
    REQUIRE(capability);
    capability->set_audit_plugin_key("printer_probe_plugin");
    capability->set_resolved_identity("bounded_printer", PluginCapabilityType::Calibration);

    json        response;
    std::string error;
    const auto  call_count = [&globals] { return globals["calls"].cast<py::list>().size(); };

    // A message just over 1 MiB is refused before Python is called.
    // Non-finite input numbers are refused before Python is called.
    const json non_finite_input = {{"value", std::numeric_limits<double>::quiet_NaN()}};
    CHECK_FALSE(capability->handle_message(non_finite_input, json::object(), response, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("finite numbers"));
    CHECK(response.is_null());
    const json nested_infinite_input = {{"list", json::array({1.0, std::numeric_limits<double>::infinity()})}};
    CHECK_FALSE(capability->handle_message(nested_infinite_input, json::object(), response, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("finite numbers"));
    CHECK(response.is_null());
    CHECK(call_count() == 0);

    const std::string oversized_message(1024 * 1024 - 1, 'm');
    CHECK_FALSE(capability->handle_message(oversized_message, json::object(), response, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("1 MiB"));
    CHECK(response.is_null());
    CHECK(call_count() == 0);

    // A message whose JSON encoding is exactly 1 MiB is accepted and echoed within the bound.
    const std::string exact_message(1024 * 1024 - 2, 'm');
    REQUIRE(capability->handle_message(exact_message, json::object(), response, error));
    CHECK(error.empty());
    CHECK(response.get<std::string>() == exact_message);
    CHECK(call_count() == 1);

    // A response over the bound is refused with a clear error.
    CHECK_FALSE(capability->handle_message(json{{"case", "big_response"}}, json::object(), response, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("larger than 1 MiB"));
    CHECK(response.is_null());

    // A cyclic Python return value fails JSON conversion instead of recursing forever.
    CHECK_FALSE(capability->handle_message(json{{"case", "cycle"}}, json::object(), response, error));
    CHECK(error == "The printer calibration plugin failed. See the log for details.");
    CHECK(response.is_null());

    // Unsupported Python return types, including nested ones, fail JSON conversion.
    for (const char* unsupported : {"unsupported", "set", "non_string_key", "nested_unsupported"}) {
        INFO(unsupported);
        response = 42;
        error.clear();
        CHECK_FALSE(capability->handle_message(json{{"case", unsupported}}, json::object(), response, error));
        CHECK(error == "The printer calibration plugin failed. See the log for details.");
        CHECK(response.is_null());
    }

    // Non-finite floats in the response are rejected rather than serialized.
    for (const char* non_finite : {"nan_response", "inf_response", "neg_inf_response"}) {
        INFO(non_finite);
        response = 42;
        error.clear();
        CHECK_FALSE(capability->handle_message(json{{"case", non_finite}}, json::object(), response, error));
        CHECK(error == "The printer calibration plugin failed. See the log for details.");
        CHECK(response.is_null());
    }

    // The strict budget charges each small integer by its actual encoded length, so a large list
    // of zeros fits under 1 MiB while a list over the budget is rejected.
    response = 42;
    error.clear();
    REQUIRE(capability->handle_message(json{{"case", "many_zeros"}}, json::object(), response, error));
    CHECK(error.empty());
    REQUIRE(response.is_array());
    CHECK(response.size() == 50000);
    CHECK(response.front() == 0);
    CHECK(response.back() == 0);
    CHECK_FALSE(capability->handle_message(json{{"case", "many_zeros_over"}}, json::object(), response, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("larger than 1 MiB"));
    CHECK(response.is_null());

    // Every supported JSON-compatible return type converts, with bytes as a string and tuples as arrays.
    REQUIRE(capability->handle_message(json{{"case", "all_types"}}, json::object(), response, error));
    CHECK(response == json{{"int", 1}, {"float", 1.5}, {"bool", true}, {"str", "text"},
                           {"bytes", "raw"}, {"list", {1, "two"}}, {"tuple", {3, false}}, {"none", nullptr}});

    // A raising hook reports a generic user-facing failure.
    response = 42;
    CHECK_FALSE(capability->handle_message(json{{"case", "raise"}}, json::object(), response, error));
    CHECK(error == "The printer calibration plugin failed. See the log for details.");
    CHECK(response.is_null());

    // Excessively nested input is refused before dispatch.
    json deep = 1;
    for (int i = 0; i < kMaxJsonConversionDepth + 20; ++i)
        deep = json::array({deep});
    const std::size_t calls_before_deep = call_count();
    CHECK_FALSE(capability->handle_message(deep, json::object(), response, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("nested too deeply"));
    CHECK(call_count() == calls_before_deep);

    // Ordinary nested values and non-object JSON messages round-trip.
    json shallow = 1;
    for (int i = 0; i < 8; ++i)
        shallow = json::array({shallow});
    REQUIRE(capability->handle_message(shallow, json::object(), response, error));
    CHECK(response == shallow);
    const json mixed = json::array({json(1), json("two"), json(nullptr)});
    REQUIRE(capability->handle_message(mixed, json::object(), response, error));
    CHECK(response == mixed);
}

TEST_CASE("validate_printer_calibration_message accepts valid payloads and enforces depth and size bounds",
          "[PluginCalibration]")
{
    std::string error = "old";
    const json  valid_object = {{"cmd", "ping"},
                                {"nested", {{"list", {1, 2, 3}}, {"flag", true}, {"nothing", nullptr}}}};
    CHECK(GUI::validate_printer_calibration_message(valid_object, error));
    CHECK(error.empty());

    for (const json& valid : std::vector<json>{json(nullptr), json(true), json(42), json(3.5), json("text"),
                                               json::array({1, "two", false})}) {
        error = "old";
        INFO(valid.dump());
        CHECK(GUI::validate_printer_calibration_message(valid, error));
        CHECK(error.empty());
    }

    // The JSON encoding of a string adds two quote bytes, so this payload encodes to exactly 1 MiB.
    const json exact_size = std::string(GUI::kPrinterCalibrationMaxMessageBytes - 2, 'm');
    error = "old";
    CHECK(GUI::validate_printer_calibration_message(exact_size, error));
    CHECK(error.empty());

    const json oversized = std::string(GUI::kPrinterCalibrationMaxMessageBytes - 1, 'm');
    error = "old";
    CHECK_FALSE(GUI::validate_printer_calibration_message(oversized, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("1 MiB"));

    for (const double non_finite : {std::numeric_limits<double>::quiet_NaN(),
                                    std::numeric_limits<double>::infinity(),
                                    -std::numeric_limits<double>::infinity()}) {
        const json non_finite_payload = {{"value", non_finite}};
        error = "old";
        CHECK_FALSE(GUI::validate_printer_calibration_message(non_finite_payload, error));
        CHECK_THAT(error, Catch::Matchers::ContainsSubstring("finite numbers"));
    }
    const json nested_infinite = {{"list", json::array({1.0, std::numeric_limits<double>::infinity()})}};
    error = "old";
    CHECK_FALSE(GUI::validate_printer_calibration_message(nested_infinite, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("finite numbers"));

    // The raw envelope headroom is the public budget knob the WebPanel guard uses.
    CHECK(GUI::kPrinterCalibrationMaxEnvelopeBytes == GUI::kPrinterCalibrationMaxMessageBytes + 64 * 1024);

    json within_depth = 1;
    for (int i = 0; i < kMaxJsonConversionDepth - 1; ++i)
        within_depth = json::array({within_depth});
    error = "old";
    CHECK(GUI::validate_printer_calibration_message(within_depth, error));
    CHECK(error.empty());

    json beyond_depth = 1;
    for (int i = 0; i < kMaxJsonConversionDepth; ++i)
        beyond_depth = json::array({beyond_depth});
    error = "old";
    CHECK_FALSE(GUI::validate_printer_calibration_message(beyond_depth, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("nested too deeply"));
}

TEST_CASE("build_printer_calibration_page injects the trusted preamble before headless plugin content",
          "[PluginCalibration]")
{
    const json snapshot = {{"connected", true},
                           {"nested", {{"text", "</script><script>alert(1)</script>"}}}};
    const std::string page = GUI::build_printer_calibration_page(
        R"(<title>Plugin title</title><script>window.pluginCode = "ran";</script><body>Hello</body>)", snapshot);
    const std::size_t head_pos   = page.find("<head>");
    const std::size_t csp_pos    = page.find("Content-Security-Policy");
    const std::size_t bridge_pos = page.find("window.orcaPrinterCalibration");
    const std::size_t title_pos  = page.find("<title>Plugin title</title>");
    const std::size_t script_pos = page.find("window.pluginCode");
    REQUIRE(head_pos != std::string::npos);
    REQUIRE(csp_pos != std::string::npos);
    REQUIRE(bridge_pos != std::string::npos);
    REQUIRE(title_pos != std::string::npos);
    REQUIRE(script_pos != std::string::npos);
    CHECK(head_pos == 0);
    CHECK(head_pos < csp_pos);
    CHECK(csp_pos < bridge_pos);
    CHECK(bridge_pos < title_pos);
    CHECK(title_pos < script_pos);
    CHECK(page.find("\"connected\":true") != std::string::npos);
    CHECK(page.find("</script><script>alert(1)") == std::string::npos);
}

TEST_CASE("build_printer_calibration_page skips comments, quoted attributes and raw-text before finding head",
          "[PluginCalibration]")
{
    const json snapshot = {{"online", true}};

    const std::string comment_page = GUI::build_printer_calibration_page(
        R"(<!-- <head>fake</head> --><title>Comment title</title>)", snapshot);
    const std::size_t comment_end   = comment_page.find("-->");
    const std::size_t head_pos      = comment_page.find("<head><meta");
    const std::size_t title_pos     = comment_page.find("<title>Comment title</title>");
    REQUIRE(comment_end != std::string::npos);
    REQUIRE(head_pos != std::string::npos);
    REQUIRE(title_pos != std::string::npos);
    CHECK(comment_page.rfind("<!-- <head>fake</head> -->", 0) == 0);
    CHECK(head_pos == comment_end + 3);
    CHECK(head_pos < title_pos);
    CHECK(comment_page.find("Content-Security-Policy") < title_pos);

    const std::string quoted_page = GUI::build_printer_calibration_page(
        R"(<html data-x=">"><head data-y="a>b"><title>Quoted</title></head><body>Body</body></html>)", snapshot);
    const std::string open_head = R"(<head data-y="a>b">)";
    const std::size_t open_head_pos = quoted_page.find(open_head);
    const std::size_t quoted_csp    = quoted_page.find("Content-Security-Policy");
    const std::size_t quoted_title  = quoted_page.find("<title>Quoted</title>");
    REQUIRE(open_head_pos != std::string::npos);
    REQUIRE(quoted_csp != std::string::npos);
    REQUIRE(quoted_title != std::string::npos);
    CHECK(quoted_page.rfind(R"(<html data-x=">">)", 0) == 0);
    CHECK(quoted_page.find("<head>") == std::string::npos);
    CHECK(open_head_pos + open_head.size() < quoted_csp);
    CHECK(quoted_csp < quoted_title);

    const std::string raw_text_page = GUI::build_printer_calibration_page(
        R"(<script>var marker = "<head>";</script><title>After script</title>)", snapshot);
    const std::size_t raw_bridge = raw_text_page.find("window.orcaPrinterCalibration");
    const std::size_t raw_marker = raw_text_page.find("var marker = \"<head>\";");
    const std::size_t raw_title  = raw_text_page.find("<title>After script</title>");
    REQUIRE(raw_bridge != std::string::npos);
    REQUIRE(raw_marker != std::string::npos);
    REQUIRE(raw_title != std::string::npos);
    CHECK(raw_text_page.rfind("<head>", 0) == 0);
    CHECK(raw_bridge < raw_marker);
    CHECK(raw_marker < raw_title);
}

TEST_CASE("build_printer_calibration_page inserts inside an existing head and preserves a leading doctype",
          "[PluginCalibration]")
{
    const json snapshot = {{"state", "idle"}};
    const std::string doctype = "<!DOCTYPE html>";
    const std::string normal = doctype +
                               R"(<html><head><meta charset="utf-8"><title>Existing</title></head><body>Body</body></html>)";
    const std::string page   = GUI::build_printer_calibration_page(normal, snapshot);
    const std::size_t head_pos    = page.find("<head>");
    const std::size_t csp_pos     = page.find("Content-Security-Policy");
    const std::size_t bridge_pos  = page.find("window.orcaPrinterCalibration");
    const std::size_t charset_pos = page.find(R"(<meta charset="utf-8">)");
    const std::size_t title_pos   = page.find("<title>Existing</title>");
    REQUIRE(head_pos != std::string::npos);
    REQUIRE(csp_pos != std::string::npos);
    REQUIRE(bridge_pos != std::string::npos);
    REQUIRE(charset_pos != std::string::npos);
    REQUIRE(title_pos != std::string::npos);
    CHECK(page.rfind(doctype, 0) == 0);
    CHECK(head_pos < csp_pos);
    CHECK(csp_pos < bridge_pos);
    CHECK(bridge_pos < charset_pos);
    CHECK(charset_pos < title_pos);
    CHECK(page.find("<head>") == page.rfind("<head>"));

    const std::string headless = "<!DOCTYPE html>\n<!-- lead --><title>Doc</title><body>Body</body>";
    const std::string doc      = GUI::build_printer_calibration_page(headless, snapshot);
    const std::size_t doc_doctype = doc.find("<!DOCTYPE html>");
    const std::size_t doc_comment = doc.find("<!-- lead -->");
    const std::size_t doc_head    = doc.find("<head>");
    const std::size_t doc_title   = doc.find("<title>Doc</title>");
    REQUIRE(doc_doctype != std::string::npos);
    REQUIRE(doc_comment != std::string::npos);
    REQUIRE(doc_head != std::string::npos);
    REQUIRE(doc_title != std::string::npos);
    CHECK(doc.rfind("<!DOCTYPE html>", 0) == 0);
    CHECK(doc_doctype < doc_comment);
    CHECK(doc_comment < doc_head);
    CHECK(doc_head < doc_title);
}

TEST_CASE("build_printer_calibration_page places the preamble before leading text and unexpected declarations",
          "[PluginCalibration]")
{
    const json snapshot = {{"ready", true}};

    const std::string text_page =
        GUI::build_printer_calibration_page("Intro<head><title>Example</title></head>", snapshot);
    const std::size_t csp_pos    = text_page.find("Content-Security-Policy");
    const std::size_t bridge_pos = text_page.find("window.orcaPrinterCalibration");
    const std::size_t intro_pos  = text_page.find("Intro");
    const std::size_t head_pos   = text_page.find("<head>", intro_pos);
    const std::size_t title_pos  = text_page.find("<title>Example</title>");
    REQUIRE(csp_pos != std::string::npos);
    REQUIRE(bridge_pos != std::string::npos);
    REQUIRE(intro_pos != std::string::npos);
    REQUIRE(head_pos != std::string::npos);
    REQUIRE(title_pos != std::string::npos);
    CHECK(text_page.rfind("<head><meta", 0) == 0);
    CHECK(csp_pos < intro_pos);
    CHECK(bridge_pos < intro_pos);
    CHECK(intro_pos < head_pos);
    CHECK(head_pos < title_pos);

    const std::string xml_page = GUI::build_printer_calibration_page(
        R"(<?xml version="1.0"?><title>XML title</title>)", snapshot);
    const std::size_t xml_csp    = xml_page.find("Content-Security-Policy");
    const std::size_t xml_bridge = xml_page.find("window.orcaPrinterCalibration");
    const std::size_t xml_marker = xml_page.find(R"(<?xml version="1.0"?>)");
    const std::size_t xml_title  = xml_page.find("<title>XML title</title>");
    REQUIRE(xml_csp != std::string::npos);
    REQUIRE(xml_bridge != std::string::npos);
    REQUIRE(xml_marker != std::string::npos);
    REQUIRE(xml_title != std::string::npos);
    CHECK(xml_page.rfind("<head><meta", 0) == 0);
    CHECK(xml_csp < xml_marker);
    CHECK(xml_bridge < xml_marker);
    CHECK(xml_marker < xml_title);

    const std::string bad_page =
        GUI::build_printer_calibration_page("<!DOCTYPE html><!-- ok --><!bad><title>Bad title</title>", snapshot);
    const std::size_t bad_doctype = bad_page.find("<!DOCTYPE html>");
    const std::size_t bad_comment = bad_page.find("<!-- ok -->");
    const std::size_t bad_csp     = bad_page.find("Content-Security-Policy");
    const std::size_t bad_bridge  = bad_page.find("window.orcaPrinterCalibration");
    const std::size_t bad_marker  = bad_page.find("<!bad>");
    const std::size_t bad_title   = bad_page.find("<title>Bad title</title>");
    REQUIRE(bad_doctype != std::string::npos);
    REQUIRE(bad_comment != std::string::npos);
    REQUIRE(bad_csp != std::string::npos);
    REQUIRE(bad_bridge != std::string::npos);
    REQUIRE(bad_marker != std::string::npos);
    REQUIRE(bad_title != std::string::npos);
    CHECK(bad_page.rfind("<!DOCTYPE html>", 0) == 0);
    CHECK(bad_doctype < bad_comment);
    CHECK(bad_comment < bad_csp);
    CHECK(bad_csp < bad_marker);
    CHECK(bad_bridge < bad_marker);
    CHECK(bad_marker < bad_title);
}

TEST_CASE("build_printer_calibration_page stops before malformed heads, comments and declarations",
          "[PluginCalibration]")
{
    const json snapshot = {{"ready", true}};

    const std::string bad_head =
        GUI::build_printer_calibration_page(R"(<head.foo><title>Bad head</title></head>)", snapshot);
    const std::size_t bad_head_csp    = bad_head.find("Content-Security-Policy");
    const std::size_t bad_head_bridge = bad_head.find("window.orcaPrinterCalibration");
    const std::size_t bad_head_marker = bad_head.find("<head.foo>");
    const std::size_t bad_head_title  = bad_head.find("<title>Bad head</title>");
    REQUIRE(bad_head_csp != std::string::npos);
    REQUIRE(bad_head_bridge != std::string::npos);
    REQUIRE(bad_head_marker != std::string::npos);
    REQUIRE(bad_head_title != std::string::npos);
    CHECK(bad_head.rfind("<head><meta", 0) == 0);
    CHECK(bad_head_csp < bad_head_marker);
    CHECK(bad_head_bridge < bad_head_marker);
    CHECK(bad_head_marker < bad_head_title);

    const std::string unclosed_comment = GUI::build_printer_calibration_page(
        R"(<!-- never closed <head><title>Unclosed</title></head>)", snapshot);
    const std::size_t unclosed_csp    = unclosed_comment.find("Content-Security-Policy");
    const std::size_t unclosed_bridge = unclosed_comment.find("window.orcaPrinterCalibration");
    const std::size_t unclosed_marker = unclosed_comment.find("<!-- never closed");
    const std::size_t unclosed_title  = unclosed_comment.find("<title>Unclosed</title>");
    REQUIRE(unclosed_csp != std::string::npos);
    REQUIRE(unclosed_bridge != std::string::npos);
    REQUIRE(unclosed_marker != std::string::npos);
    REQUIRE(unclosed_title != std::string::npos);
    CHECK(unclosed_comment.rfind("<head><meta", 0) == 0);
    CHECK(unclosed_csp < unclosed_marker);
    CHECK(unclosed_bridge < unclosed_marker);
    CHECK(unclosed_marker < unclosed_title);

    const std::string malformed_comment =
        GUI::build_printer_calibration_page(R"(<!--><title>Malformed comment</title>)", snapshot);
    const std::size_t malformed_csp =
        malformed_comment.find("Content-Security-Policy");
    const std::size_t malformed_marker = malformed_comment.find("<!-->");
    const std::size_t malformed_title  = malformed_comment.find("<title>Malformed comment</title>");
    REQUIRE(malformed_csp != std::string::npos);
    REQUIRE(malformed_marker != std::string::npos);
    REQUIRE(malformed_title != std::string::npos);
    CHECK(malformed_comment.rfind("<head><meta", 0) == 0);
    CHECK(malformed_csp < malformed_marker);
    CHECK(malformed_marker < malformed_title);

    const std::string malformed_doctype =
        GUI::build_printer_calibration_page(R"(<!DOCTYPEhtml><title>Bad doctype</title>)", snapshot);
    const std::size_t malformed_doctype_csp =
        malformed_doctype.find("Content-Security-Policy");
    const std::size_t malformed_doctype_marker = malformed_doctype.find("<!DOCTYPEhtml>");
    const std::size_t malformed_doctype_title  = malformed_doctype.find("<title>Bad doctype</title>");
    REQUIRE(malformed_doctype_csp != std::string::npos);
    REQUIRE(malformed_doctype_marker != std::string::npos);
    REQUIRE(malformed_doctype_title != std::string::npos);
    CHECK(malformed_doctype.rfind("<head><meta", 0) == 0);
    CHECK(malformed_doctype_csp < malformed_doctype_marker);
    CHECK(malformed_doctype_marker < malformed_doctype_title);

    const std::string form_feed = GUI::build_printer_calibration_page("\f<head><title>FF</title></head>", snapshot);
    const std::size_t ff_head   = form_feed.find("<head>");
    const std::size_t ff_csp    = form_feed.find("Content-Security-Policy");
    const std::size_t ff_title  = form_feed.find("<title>FF</title>");
    REQUIRE(ff_head != std::string::npos);
    REQUIRE(ff_csp != std::string::npos);
    REQUIRE(ff_title != std::string::npos);
    CHECK(form_feed.rfind("\f<head>", 0) == 0);
    CHECK(ff_head < ff_csp);
    CHECK(ff_csp < ff_title);
    CHECK(form_feed.find("<head>") == form_feed.rfind("<head>"));

    const std::string form_feed_mid =
        GUI::build_printer_calibration_page("<html>\f<head><title>FF mid</title></head></html>", snapshot);
    const std::size_t ff_mid_head  = form_feed_mid.find("<head>");
    const std::size_t ff_mid_csp   = form_feed_mid.find("Content-Security-Policy");
    const std::size_t ff_mid_title = form_feed_mid.find("<title>FF mid</title>");
    REQUIRE(ff_mid_head != std::string::npos);
    REQUIRE(ff_mid_csp != std::string::npos);
    REQUIRE(ff_mid_title != std::string::npos);
    CHECK(ff_mid_head < ff_mid_csp);
    CHECK(ff_mid_csp < ff_mid_title);
    CHECK(form_feed_mid.find("<head>") == form_feed_mid.rfind("<head>"));
}

TEST_CASE("build_printer_calibration_page stops before ambiguous and nested comments", "[PluginCalibration]")
{
    const json snapshot = {{"ready", true}};

    const std::string ambiguous = GUI::build_printer_calibration_page(
        R"(<!-->Intro<!-- ok --><head><title>Ambiguous</title></head><script>window.after = true;</script>)",
        snapshot);
    const std::size_t amb_csp    = ambiguous.find("Content-Security-Policy");
    const std::size_t amb_bridge = ambiguous.find("window.orcaPrinterCalibration");
    const std::size_t amb_marker = ambiguous.find("<!-->Intro");
    const std::size_t amb_intro  = ambiguous.find("Intro");
    const std::size_t amb_head   = ambiguous.find("<head>", amb_intro);
    const std::size_t amb_title  = ambiguous.find("<title>Ambiguous</title>");
    const std::size_t amb_script = ambiguous.find("window.after = true;");
    REQUIRE(amb_csp != std::string::npos);
    REQUIRE(amb_bridge != std::string::npos);
    REQUIRE(amb_marker != std::string::npos);
    REQUIRE(amb_intro != std::string::npos);
    REQUIRE(amb_head != std::string::npos);
    REQUIRE(amb_title != std::string::npos);
    REQUIRE(amb_script != std::string::npos);
    CHECK(ambiguous.rfind("<head><meta", 0) == 0);
    CHECK(amb_csp < amb_marker);
    CHECK(amb_bridge < amb_marker);
    CHECK(amb_marker < amb_intro);
    CHECK(amb_intro < amb_head);
    CHECK(amb_head < amb_title);
    CHECK(amb_title < amb_script);

    const auto check_preamble_before_comment = [&](const std::string& input, const std::string& marker,
                                                   const std::string& title_marker) {
        const std::string page = GUI::build_printer_calibration_page(input, snapshot);
        const std::size_t csp  = page.find("Content-Security-Policy");
        const std::size_t bridge = page.find("window.orcaPrinterCalibration");
        const std::size_t mark = page.find(marker);
        const std::size_t title = page.find(title_marker);
        INFO(input);
        REQUIRE(page.rfind("<head><meta", 0) == 0);
        REQUIRE(csp != std::string::npos);
        REQUIRE(bridge != std::string::npos);
        REQUIRE(mark != std::string::npos);
        REQUIRE(title != std::string::npos);
        CHECK(csp < mark);
        CHECK(bridge < mark);
        CHECK(mark < title);
    };

    check_preamble_before_comment(R"(<!---><title>Dash comment</title>)", "<!--->",
                                  "<title>Dash comment</title>");
    check_preamble_before_comment(R"(<!----><title>Empty comment</title>)", "<!---->",
                                  "<title>Empty comment</title>");
    check_preamble_before_comment(R"(<!-- --!> --><title>Bang comment</title>)", "<!-- --!> -->",
                                  "<title>Bang comment</title>");
    check_preamble_before_comment(R"(<!-- outer <!-- inner --> --><title>Nested comment</title>)",
                                  "<!-- outer <!-- inner", "<title>Nested comment</title>");

    const std::string after_doctype =
        GUI::build_printer_calibration_page("<!DOCTYPE html><!-- lead ok --><title>After doctype</title>", snapshot);
    const std::size_t after_doctype_pos = after_doctype.find("<!DOCTYPE html>");
    const std::size_t after_comment     = after_doctype.find("<!-- lead ok -->");
    const std::size_t after_head        = after_doctype.find("<head>");
    const std::size_t after_title       = after_doctype.find("<title>After doctype</title>");
    REQUIRE(after_doctype_pos != std::string::npos);
    REQUIRE(after_comment != std::string::npos);
    REQUIRE(after_head != std::string::npos);
    REQUIRE(after_title != std::string::npos);
    CHECK(after_doctype.rfind("<!DOCTYPE html>", 0) == 0);
    CHECK(after_doctype_pos < after_comment);
    CHECK(after_comment < after_head);
    CHECK(after_head < after_title);

    const std::string before_doctype =
        GUI::build_printer_calibration_page("<!-- lead ok --><!DOCTYPE html><title>Before doctype</title>", snapshot);
    const std::size_t before_comment = before_doctype.find("<!-- lead ok -->");
    const std::size_t before_doctype_pos = before_doctype.find("<!DOCTYPE html>");
    const std::size_t before_head    = before_doctype.find("<head>");
    const std::size_t before_title   = before_doctype.find("<title>Before doctype</title>");
    REQUIRE(before_comment != std::string::npos);
    REQUIRE(before_doctype_pos != std::string::npos);
    REQUIRE(before_head != std::string::npos);
    REQUIRE(before_title != std::string::npos);
    CHECK(before_doctype.rfind("<!-- lead ok -->", 0) == 0);
    CHECK(before_comment < before_doctype_pos);
    CHECK(before_doctype_pos < before_head);
    CHECK(before_head < before_title);

    const std::string malformed_then_script = GUI::build_printer_calibration_page(
        R"(<!DOCTYPE html><!--><script>window.bad = true;</script>)", snapshot);
    const std::size_t bad_doctype_pos = malformed_then_script.find("<!DOCTYPE html>");
    const std::size_t bad_script_csp  = malformed_then_script.find("Content-Security-Policy");
    const std::size_t bad_script_mark = malformed_then_script.find("<!--><script>");
    const std::size_t bad_script_pos  = malformed_then_script.find("window.bad = true;");
    REQUIRE(bad_doctype_pos != std::string::npos);
    REQUIRE(bad_script_csp != std::string::npos);
    REQUIRE(bad_script_mark != std::string::npos);
    REQUIRE(bad_script_pos != std::string::npos);
    CHECK(malformed_then_script.rfind("<!DOCTYPE html>", 0) == 0);
    CHECK(bad_doctype_pos < bad_script_csp);
    CHECK(bad_script_csp < bad_script_mark);
    CHECK(bad_script_mark < bad_script_pos);
}

TEST_CASE("build_printer_calibration_page validates head attributes and simple doctypes conservatively",
          "[PluginCalibration]")
{
    const json snapshot = {{"state", "printing"}};

    const std::string broken_attr = GUI::build_printer_calibration_page(
        R"(<head data-x=foo">Intro<!-- " --><title>Broken attr</title></head>)", snapshot);
    const std::size_t broken_csp    = broken_attr.find("Content-Security-Policy");
    const std::size_t broken_bridge = broken_attr.find("window.orcaPrinterCalibration");
    const std::size_t broken_tag    = broken_attr.find(R"(<head data-x=foo">)");
    const std::size_t broken_intro  = broken_attr.find("Intro");
    const std::size_t broken_comment = broken_attr.find(R"(<!-- " -->)");
    const std::size_t broken_title  = broken_attr.find("<title>Broken attr</title>");
    REQUIRE(broken_csp != std::string::npos);
    REQUIRE(broken_bridge != std::string::npos);
    REQUIRE(broken_tag != std::string::npos);
    REQUIRE(broken_intro != std::string::npos);
    REQUIRE(broken_comment != std::string::npos);
    REQUIRE(broken_title != std::string::npos);
    CHECK(broken_attr.rfind("<head><meta", 0) == 0);
    CHECK(broken_csp < broken_tag);
    CHECK(broken_bridge < broken_tag);
    CHECK(broken_tag < broken_intro);
    CHECK(broken_intro < broken_comment);
    CHECK(broken_comment < broken_title);

    const std::string complex_doctype = GUI::build_printer_calibration_page(
        R"(<!DOCTYPE html PUBLIC "a>b"><title>Complex doctype</title>)", snapshot);
    const std::size_t complex_csp    = complex_doctype.find("Content-Security-Policy");
    const std::size_t complex_bridge = complex_doctype.find("window.orcaPrinterCalibration");
    const std::size_t complex_tag    = complex_doctype.find(R"(<!DOCTYPE html PUBLIC "a>b">)");
    const std::size_t complex_title  = complex_doctype.find("<title>Complex doctype</title>");
    REQUIRE(complex_csp != std::string::npos);
    REQUIRE(complex_bridge != std::string::npos);
    REQUIRE(complex_tag != std::string::npos);
    REQUIRE(complex_title != std::string::npos);
    CHECK(complex_doctype.rfind("<head><meta", 0) == 0);
    CHECK(complex_csp < complex_tag);
    CHECK(complex_bridge < complex_tag);
    CHECK(complex_tag < complex_title);

    const std::string misquoted_doctype = GUI::build_printer_calibration_page(
        R"(<!DOCTYPE html "unterminated><title>Misquoted doctype</title>)", snapshot);
    const std::size_t misquoted_csp    = misquoted_doctype.find("Content-Security-Policy");
    const std::size_t misquoted_tag    = misquoted_doctype.find(R"(<!DOCTYPE html "unterminated>)");
    const std::size_t misquoted_title  = misquoted_doctype.find("<title>Misquoted doctype</title>");
    REQUIRE(misquoted_csp != std::string::npos);
    REQUIRE(misquoted_tag != std::string::npos);
    REQUIRE(misquoted_title != std::string::npos);
    CHECK(misquoted_doctype.rfind("<head><meta", 0) == 0);
    CHECK(misquoted_csp < misquoted_tag);
    CHECK(misquoted_tag < misquoted_title);

    const std::string valid_quoted = GUI::build_printer_calibration_page(
        R"(<html data-x="a > b"><head data-y="c > d"><title>Valid quoted</title></head><body>Body</body></html>)",
        snapshot);
    const std::string open_head = R"(<head data-y="c > d">)";
    const std::size_t valid_head = valid_quoted.find(open_head);
    const std::size_t valid_csp  = valid_quoted.find("Content-Security-Policy");
    const std::size_t valid_title = valid_quoted.find("<title>Valid quoted</title>");
    REQUIRE(valid_head != std::string::npos);
    REQUIRE(valid_csp != std::string::npos);
    REQUIRE(valid_title != std::string::npos);
    CHECK(valid_quoted.rfind(R"(<html data-x="a > b">)", 0) == 0);
    CHECK(valid_quoted.find("<head>") == std::string::npos);
    CHECK(valid_head + open_head.size() < valid_csp);
    CHECK(valid_csp < valid_title);
    CHECK(valid_quoted.find("</head><body>Body</body></html>") != std::string::npos);

    const std::string mixed_case_doctype = GUI::build_printer_calibration_page(
        "<!DoCtYpE   html  ><title>Case doctype</title>", snapshot);
    const std::size_t mixed_doctype_pos = mixed_case_doctype.find("<!DoCtYpE   html  >");
    const std::size_t mixed_doctype_csp = mixed_case_doctype.find("Content-Security-Policy");
    const std::size_t mixed_doctype_title = mixed_case_doctype.find("<title>Case doctype</title>");
    REQUIRE(mixed_doctype_pos != std::string::npos);
    REQUIRE(mixed_doctype_csp != std::string::npos);
    REQUIRE(mixed_doctype_title != std::string::npos);
    CHECK(mixed_case_doctype.rfind("<!DoCtYpE   html  >", 0) == 0);
    CHECK(mixed_doctype_pos < mixed_doctype_csp);
    CHECK(mixed_doctype_csp < mixed_doctype_title);

    const auto check_malformed_head = [&](const std::string& input, const std::string& tag_marker,
                                          const std::string& title_marker) {
        const std::string page   = GUI::build_printer_calibration_page(input, snapshot);
        const std::size_t csp    = page.find("Content-Security-Policy");
        const std::size_t bridge = page.find("window.orcaPrinterCalibration");
        const std::size_t tag    = page.find(tag_marker);
        const std::size_t title  = page.find(title_marker);
        INFO(input);
        REQUIRE(page.rfind("<head><meta", 0) == 0);
        REQUIRE(csp != std::string::npos);
        REQUIRE(bridge != std::string::npos);
        REQUIRE(tag != std::string::npos);
        REQUIRE(title != std::string::npos);
        CHECK(csp < tag);
        CHECK(bridge < tag);
        CHECK(tag < title);
    };
    check_malformed_head(R"(<head a=<b><title>Malformed value</title></head>)", "<head a=<b>",
                         "<title>Malformed value</title>");
    check_malformed_head(R"(<head data-x="oops><title>Unbalanced quote</title></head>)", R"(<head data-x="oops>)",
                         "<title>Unbalanced quote</title>");
    check_malformed_head(R"(<head / foo><title>Ambiguous slash</title></head>)", "<head / foo>",
                         "<title>Ambiguous slash</title>");
    check_malformed_head(R"(<head attr=foo/bar><title>Slash value</title></head>)", "<head attr=foo/bar>",
                         "<title>Slash value</title>");
}

TEST_CASE("printer_calibration_navigation_allowed accepts hosted document fragments and rejects everything else",
          "[PluginCalibration]")
{
    const wxString content   = GUI::web_hosting::content_base_url();
    const wxString bootstrap = GUI::web_hosting::bootstrap_url();
    const auto allowed = [](const wxString& url, bool expected) {
        INFO(url.utf8_string());
        CHECK(GUI::printer_calibration_navigation_allowed(url) == expected);
    };

    allowed(wxString(), true);
    allowed(wxString::FromAscii("about:blank"), true);
    allowed(wxString::FromAscii("about:blank#step2"), true);
    allowed(wxString::FromAscii("#step2"), true);
    allowed(content, true);
    allowed(content + "#section", true);
    allowed(bootstrap, true);
    allowed(bootstrap + "#fragment", true);
    allowed(content + "?x=1", false);
    allowed(wxString::FromAscii("about:blank?x=1"), false);
    allowed(wxString::FromAscii("about:srcdoc"), false);
    allowed(wxString::FromAscii("https://example.com/"), false);
    allowed(wxString::FromAscii("https://example.com/#step2"), false);
    allowed(wxString::FromAscii("http://example.com/page"), false);
    allowed(wxString::FromAscii("file:///tmp/other.html"), false);
    allowed(wxString::FromAscii("file:///tmp/other.html#fragment"), false);
    allowed(wxString::FromAscii("javascript:alert(1)"), false);
    allowed(wxString::FromAscii("data:text/html,<script>alert(1)</script>"), false);
}

TEST_CASE("printer_calibration_navigation_allowed decodes file URLs once and rejects invalid escapes",
          "[PluginCalibration]")
{
    using namespace Slic3r::GUI::web_hosting;

    // A resources path holding '#' and a space forces the hosted URL to escape them.
    const Slic3r::ScopedResourcesDir resources("web#content check");
    const wxString                  content = content_base_url();
    REQUIRE(content.find("%23") != wxString::npos);
    CHECK(GUI::printer_calibration_navigation_allowed(content));
    CHECK(GUI::printer_calibration_navigation_allowed(content + "#fragment"));

    // Doubling the encoding leaves a literal '%23' after the single required decode.
    wxString doubled = content;
    doubled.Replace("%23", "%2523");
    CHECK(doubled != content);
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(doubled));

    // A raw once-decoded URL has a literal '#' in the path, which is now ambiguous with a fragment.
    const wxString once_decoded = wxURI::Unescape(content);
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(once_decoded));

    // Invalid percent-encoded UTF-8 and malformed percent escapes are rejected.
    const wxString base_prefix = content.BeforeLast('/');
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(base_prefix + "/%FF/"));
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(content + "%FF"));
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(content + "%"));
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(base_prefix + "/%G0/"));

    // Encoded NUL is rejected before decoding so it cannot truncate a comparison string.
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(base_prefix + "/%00/"));
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(content + "%00"));
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(content + "%00#fragment"));

    // Only the file scheme is normalized case-insensitively; path bytes still compare decoded.
    const wxString upper_file = wxString::FromAscii("FILE:") + content.Mid(5);
    const wxString mixed_file = wxString::FromAscii("FiLe:") + content.Mid(5);
    CHECK(GUI::printer_calibration_navigation_allowed(upper_file));
    CHECK(GUI::printer_calibration_navigation_allowed(upper_file + "#fragment"));
    CHECK(GUI::printer_calibration_navigation_allowed(mixed_file));
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(upper_file + "guide.html"));
    CHECK_FALSE(GUI::printer_calibration_navigation_allowed(upper_file + "%00"));
}

TEST_CASE("A calibration plugin loads as a Calibration capability and keeps its identity", "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-load");

    const std::string plugin_key = "Calibration_Probe";
    const auto plugin_dir        = data_dir_guard.plugins_dir() / plugin_key;
    boost::filesystem::create_directories(plugin_dir);
    {
        std::ofstream out((plugin_dir / (plugin_key + ".py")).string(), std::ios::binary);
        out << make_calibration_plugin_source();
    }

    PluginManager& manager = PluginManager::instance();
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    const PluginCapabilityId id{PluginCapabilityType::Calibration, "probe_calibration", plugin_key};
    {
        py::gil_scoped_acquire gil;
        const auto base = manager.get_plugin_capability(id, /*only_enabled=*/true);
        REQUIRE(base);
        auto capability = std::dynamic_pointer_cast<CalibrationPluginCapability>(base);
        REQUIRE(capability);

        CHECK(capability->id() == "plugin:" + plugin_key + "/probe_calibration");
        CHECK(capability->provider() == plugin_key);
        CHECK(capability->label() == "Probe calibration");
        CHECK(capability->ui_html() == "<html>probe</html>");

        const Calib_Params defaults = capability->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false);
        CHECK_THAT(defaults.start, Catch::Matchers::WithinAbs(220.0, 1e-9));
        CHECK_THAT(defaults.end, Catch::Matchers::WithinAbs(190.0, 1e-9));
        CHECK(capability->check_message(defaults).empty());
    }

    manager.set_capability_enabled(id, false);
    CHECK_FALSE(manager.get_plugin_capability(id, /*only_enabled=*/true));
    CHECK(manager.get_plugin_capability(id, /*only_enabled=*/false));
    manager.set_capability_enabled(id, true);
    CHECK(manager.get_plugin_capability(id, /*only_enabled=*/true));

    {
        auto cancel_token = std::make_shared<std::atomic<bool>>(false);
        auto admission    = manager.begin_calibration_admission(plugin_key, "probe_calibration", cancel_token);
        REQUIRE(admission);
        CHECK_FALSE(manager.set_capability_enabled(id, false));
        CHECK_FALSE(manager.unload_plugin(plugin_key));
        CHECK(manager.get_plugin_capability(id, /*only_enabled=*/true));

        const GUI::Ops::Outcome<GUI::Ops::PluginEnabled> capability_toggle =
            GUI::Ops::set_plugin_enabled({plugin_key, "probe_calibration", PluginCapabilityType::Calibration, false});
        REQUIRE_FALSE(capability_toggle);
        CHECK(capability_toggle.refusal().kind == GUI::Ops::RefusalKind::Failed);
        CHECK(std::string(capability_toggle.refusal().code) == "capability_not_changed");
        CHECK(manager.get_plugin_capability(id, /*only_enabled=*/true));

        const GUI::Ops::Outcome<GUI::Ops::PluginEnabled> plugin_toggle =
            GUI::Ops::set_plugin_enabled({plugin_key, "", PluginCapabilityType::Unknown, false});
        REQUIRE_FALSE(plugin_toggle);
        CHECK(plugin_toggle.refusal().kind == GUI::Ops::RefusalKind::Failed);
        CHECK(std::string(plugin_toggle.refusal().code) == "not_unloaded");
        CHECK(manager.get_plugin_capability(id, /*only_enabled=*/true));

        manager.end_calibration_admission(*admission);
    }

    REQUIRE(manager.unload_plugin(plugin_key));
    CHECK_FALSE(manager.get_plugin_capability(id, /*only_enabled=*/false));
}

TEST_CASE("A mixed plugin registers desktop and printer calibrations under distinct identities",
          "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-mixed");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Mixed_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, plugin_key,
        TestCalibrationPlugins::mixed_calibration_plugin_source(
            "desktop_probe", "Desktop & probe", "printer_probe", "Printer & Probe",
            "return \"<html>printer ui</html>\"", "return {\"echo\": message}"));
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    const PluginCapabilityId desktop_id{PluginCapabilityType::Calibration, "desktop_probe", plugin_key};
    const PluginCapabilityId printer_id{PluginCapabilityType::Calibration, "printer_probe", plugin_key};
    {
        py::gil_scoped_acquire gil;
        const auto capabilities = manager.get_plugin_capabilities(plugin_key, PluginCapabilityType::Calibration, true);
        REQUIRE(capabilities.size() == 2);
        std::vector<std::string> names;
        std::vector<std::uint64_t> instances;
        for (const auto& capability : capabilities) {
            REQUIRE(capability);
            CHECK(capability->type() == PluginCapabilityType::Calibration);
            CHECK(capability->audit_plugin_key() == plugin_key);
            names.push_back(capability->name());
            instances.push_back(capability->instance_id());
        }
        CHECK(names == std::vector<std::string>{"desktop_probe", "printer_probe"});
        REQUIRE(instances.size() == 2);
        CHECK(instances[0] != 0);
        CHECK(instances[1] != 0);
        CHECK(instances[0] != instances[1]);

        const auto desktop_base = manager.get_plugin_capability(desktop_id, /*only_enabled=*/true);
        const auto printer_base = manager.get_plugin_capability(printer_id, /*only_enabled=*/true);
        REQUIRE(desktop_base);
        REQUIRE(printer_base);
        const auto desktop = std::dynamic_pointer_cast<CalibrationPluginCapability>(desktop_base);
        const auto printer = std::dynamic_pointer_cast<PrinterCalibrationPluginCapability>(printer_base);
        REQUIRE(desktop);
        REQUIRE(printer);

        CHECK(desktop->get_type() == PluginCapabilityType::Calibration);
        CHECK(desktop->id() == "plugin:" + plugin_key + "/desktop_probe");
        CHECK(desktop->provider() == plugin_key);
        CHECK(desktop->label() == "Desktop & probe");
        CHECK(desktop->ui_html() == "<html>desktop probe</html>");

        CHECK(printer->get_type() == PluginCapabilityType::Calibration);
        CHECK(printer->id() == "plugin:" + plugin_key + "/printer_probe");
        CHECK(printer->provider() == plugin_key);
        CHECK(printer->label() == "Printer & Probe");
        CHECK(printer->ui_html() == "<html>printer ui</html>");
        CHECK(printer->get_default_config() == json{{"mode", "fast"}});

        json response;
        std::string dispatch_error;
        REQUIRE(printer->handle_message(json{{"cmd", "ping"}}, json{{"connected", true}}, response, dispatch_error));
        CHECK(dispatch_error.empty());
        CHECK(response.at("echo") == json{{"cmd", "ping"}});
    }

    // Disabling one capability keeps the other loaded and usable, then it can be enabled again.
    REQUIRE(manager.set_capability_enabled(printer_id, false));
    {
        py::gil_scoped_acquire gil;
        CHECK_FALSE(manager.get_plugin_capability(printer_id, /*only_enabled=*/true));
        CHECK(manager.get_plugin_capability(printer_id, /*only_enabled=*/false));
        CHECK(manager.get_plugin_capability(desktop_id, /*only_enabled=*/true));
        const auto enabled = manager.get_plugin_capabilities(plugin_key, PluginCapabilityType::Calibration, true);
        REQUIRE(enabled.size() == 1);
        CHECK(enabled.front()->name() == "desktop_probe");
    }
    REQUIRE(manager.set_capability_enabled(printer_id, true));
    {
        py::gil_scoped_acquire gil;
        CHECK(manager.get_plugin_capability(printer_id, /*only_enabled=*/true));
        CHECK(manager.get_plugin_capabilities(plugin_key, PluginCapabilityType::Calibration, true).size() == 2);
    }

    REQUIRE(manager.unload_plugin(plugin_key));
    CHECK_FALSE(manager.is_plugin_loaded(plugin_key));
    {
        py::gil_scoped_acquire gil;
        CHECK(manager.get_plugin_capability(desktop_id, /*only_enabled=*/false) == nullptr);
        CHECK(manager.get_plugin_capability(printer_id, /*only_enabled=*/false) == nullptr);
        CHECK(manager.get_plugin_capabilities(plugin_key, PluginCapabilityType::Calibration, false).empty());
    }
    GUI::reconcile_plugin_calibrations(plugin_key);
}

TEST_CASE("A mixed plugin's printer calibration enters the registry as a hosted page with literal metadata",
          "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-printer-registry");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Printer_Registry_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, plugin_key,
        TestCalibrationPlugins::mixed_calibration_plugin_source(
            "desktop_probe", "Desktop & probe", "printer_probe", "Printer & Probe α",
            "return \"<html>printer ui</html>\"", "return {\"echo\": message}"));
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    GUI::CalibrationRegistry& registry = GUI::calibration_registry();
    const std::vector<GUI::CalibrationEntryHandle> builtin_hosted = registry.hosted_pages();
    REQUIRE(builtin_hosted.size() == 2);

    GUI::reconcile_plugin_calibrations(plugin_key);
    GUI::reconcile_plugin_calibrations(plugin_key);

    const std::string desktop_id = "plugin:" + plugin_key + "/desktop_probe";
    const std::string printer_id = "plugin:" + plugin_key + "/printer_probe";

    const GUI::CalibrationEntryHandle desktop = registry.find(desktop_id);
    REQUIRE(desktop != nullptr);
    CHECK(desktop->calibration != nullptr);
    CHECK(desktop->printer_calibration == nullptr);
    CHECK(desktop->menu_label == "Desktop & probe");

    const GUI::CalibrationEntryHandle printer = registry.find(printer_id);
    REQUIRE(printer != nullptr);
    CHECK(printer->provider == plugin_key);
    CHECK(printer->id == printer_id);
    CHECK(printer->calibration == nullptr);
    REQUIRE(printer->printer_calibration != nullptr);
    CHECK(printer->printer_calibration->id() == printer_id);
    CHECK(printer->printer_calibration->provider() == plugin_key);
    CHECK(printer->panel_label == "Printer & Probe α");
    CHECK(printer->menu_label.empty());
    CHECK(printer->tooltip.empty());
    CHECK(printer->menubar_tooltip.empty());
    CHECK(printer->submenu.empty());
    CHECK(printer->menu_group.empty());
    CHECK_FALSE(printer->translate_metadata);
    CHECK(printer->lifetime == GUI::CalibrationSessionLifetime::Fresh);
    CHECK(dynamic_cast<const CalibrationPluginCapability*>(printer->calibration.get()) == nullptr);

    const std::optional<GUI::CalibrationSession> printer_session = GUI::find_calibration_session(printer_id);
    REQUIRE(printer_session.has_value());
    CHECK(printer_session->target == GUI::CalibrationSessionTarget::HostedPage);
    CHECK(printer_session->entry == printer);
    const std::optional<GUI::CalibrationSession> desktop_session = GUI::find_calibration_session(desktop_id);
    REQUIRE(desktop_session.has_value());
    CHECK(desktop_session->target == GUI::CalibrationSessionTarget::Dialog);

    // The printer entry is appended to the hosted pages after the built-ins and is not in the menu
    // or the project-calibration listing.
    const std::vector<GUI::CalibrationEntryHandle> hosted = registry.hosted_pages();
    REQUIRE(hosted.size() == 3);
    CHECK(hosted[0] == builtin_hosted[0]);
    CHECK(hosted[1] == builtin_hosted[1]);
    CHECK(hosted[2] == printer);
    CHECK(std::find(hosted.begin(), hosted.end(), desktop) == hosted.end());
    const std::vector<GUI::PluginCalibrationEntry> listed = GUI::list_plugin_calibrations();
    const auto listed_desktop = std::find_if(listed.begin(), listed.end(),
                                             [&desktop_id](const GUI::PluginCalibrationEntry& item) { return item.id == desktop_id; });
    CHECK(listed_desktop != listed.end());
    CHECK(std::none_of(listed.begin(), listed.end(),
                       [&printer_id](const GUI::PluginCalibrationEntry& item) { return item.id == printer_id; }));

    int changes = 0;
    GUI::CalibrationSubscription subscription = registry.subscribe([&changes] { ++changes; });
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(changes == 0);
    CHECK(registry.find(printer_id) == printer);
    CHECK(registry.find(desktop_id) == desktop);
    subscription = GUI::CalibrationSubscription{};

    // Disabling the printer capability removes only its entry; enabling registers a new handle.
    REQUIRE(manager.set_capability_enabled(PluginCapabilityId{PluginCapabilityType::Calibration, "printer_probe", plugin_key}, false));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(registry.find(printer_id) == nullptr);
    CHECK(registry.find(desktop_id) == desktop);
    CHECK(registry.hosted_pages().size() == 2);

    REQUIRE(manager.set_capability_enabled(PluginCapabilityId{PluginCapabilityType::Calibration, "printer_probe", plugin_key}, true));
    GUI::reconcile_plugin_calibrations(plugin_key);
    const GUI::CalibrationEntryHandle reenabled = registry.find(printer_id);
    REQUIRE(reenabled != nullptr);
    CHECK(reenabled != printer);
    CHECK(reenabled->panel_label == "Printer & Probe α");
    REQUIRE(registry.hosted_pages().size() == 3);
    CHECK(registry.hosted_pages()[0] == builtin_hosted[0]);
    CHECK(registry.hosted_pages()[1] == builtin_hosted[1]);
    CHECK(registry.hosted_pages()[2] == reenabled);

    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(registry.find(printer_id) == nullptr);
    CHECK(registry.find(desktop_id) == nullptr);
    CHECK(registry.hosted_pages().size() == 2);
    CHECK(registry.hosted_pages()[0] == builtin_hosted[0]);
    CHECK(registry.hosted_pages()[1] == builtin_hosted[1]);
}

TEST_CASE("A printer calibration plugin entry falls back to its capability name for an empty label",
          "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-printer-label-fallback");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Printer_Label_Fallback";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, plugin_key,
        TestCalibrationPlugins::printer_calibration_plugin_source("fallback_printer", ""));
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());
    GUI::reconcile_plugin_calibrations(plugin_key);

    const std::string id = "plugin:" + plugin_key + "/fallback_printer";
    const GUI::CalibrationEntryHandle entry = GUI::calibration_registry().find(id);
    REQUIRE(entry != nullptr);
    CHECK(entry->panel_label == "fallback_printer");
    CHECK(entry->menu_label.empty());
    CHECK(entry->tooltip.empty());
    CHECK(entry->menu_group.empty());
    CHECK_FALSE(entry->translate_metadata);

    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(GUI::calibration_registry().find(id) == nullptr);
}

TEST_CASE("Reconciliation follows a printer calibration plugin capability across reload without redirect",
          "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-printer-reload");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Printer_Reload_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, plugin_key,
        TestCalibrationPlugins::printer_calibration_plugin_source("printer_probe", "Old printer label"));
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());
    GUI::reconcile_plugin_calibrations(plugin_key);

    const std::string id = "plugin:" + plugin_key + "/printer_probe";
    GUI::CalibrationRegistry& registry = GUI::calibration_registry();
    const GUI::CalibrationEntryHandle old_entry = registry.find(id);
    REQUIRE(old_entry != nullptr);
    const std::shared_ptr<const GUI::PrinterCalibration> old_facet = old_entry->printer_calibration;
    REQUIRE(old_facet != nullptr);

    // Removing the entry leaves the retained handle and its facet alive but unreachable.
    REQUIRE(registry.remove(id));
    CHECK(registry.find(id) == nullptr);
    CHECK(old_entry->id == id);
    CHECK(old_entry->panel_label == "Old printer label");
    CHECK(old_facet->id() == id);
    CHECK(old_facet->provider() == plugin_key);
    GUI::reconcile_plugin_calibrations(plugin_key);
    const GUI::CalibrationEntryHandle restored = registry.find(id);
    REQUIRE(restored != nullptr);
    CHECK(restored != old_entry);
    CHECK(restored->printer_calibration != old_facet);

    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(registry.find(id) == nullptr);

    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, plugin_key,
        TestCalibrationPlugins::printer_calibration_plugin_source(
            "printer_probe", "New printer label", "return \"<html>new printer ui</html>\"",
            "return {\"version\": 2}"));
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("reload error: " << error);
    CHECK(error.empty());
    GUI::reconcile_plugin_calibrations(plugin_key);

    const GUI::CalibrationEntryHandle replacement = registry.find(id);
    REQUIRE(replacement != nullptr);
    CHECK(replacement != restored);
    CHECK(replacement != old_entry);
    CHECK(replacement->panel_label == "New printer label");
    CHECK(replacement->printer_calibration != nullptr);
    CHECK(replacement->printer_calibration != old_facet);
    CHECK(old_entry->panel_label == "Old printer label");
    CHECK(restored->panel_label == "Old printer label");

    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(registry.find(id) == nullptr);
}

TEST_CASE("A printer calibration plugin page keeps its registration identity and rejects stale dispatch",
          "[PluginCalibration][Plugin]")
{
#if defined(__linux__)
    if (!has_display())
        SKIP("This test needs a display (for example, xvfb-run).");
#endif
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
    if (wxTheApp == nullptr)
        wxApp::SetInstance(new wxApp);
    wxInitializer init;
    REQUIRE(init.IsOk());
    wxDialog parent(nullptr, wxID_ANY, "Printer calibration page");

    ScopedDataDir data_dir_guard("calibration-plugin-printer-page");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Printer_Page_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, plugin_key,
        TestCalibrationPlugins::printer_calibration_plugin_source(
            "printer_probe", "Printer & Page", "return \"<html>printer page</html>\"",
            "return {\"version\": 1, \"echo\": message, \"printer\": printer}"));
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());
    GUI::reconcile_plugin_calibrations(plugin_key);

    const std::string id = "plugin:" + plugin_key + "/printer_probe";
    GUI::CalibrationRegistry& registry = GUI::calibration_registry();
    const GUI::CalibrationEntryHandle entry = registry.find(id);
    REQUIRE(entry != nullptr);

    std::unique_ptr<GUI::PrinterCalibrationPluginWizard> wizard1 = make_plugin_wizard(entry, &parent);
    REQUIRE(wizard1 != nullptr);
    const GUI::PrinterCalibrationPluginTarget target1 = wizard1->target();
    CHECK(target1.id == id);
    CHECK(target1.plugin_key == plugin_key);
    CHECK(target1.capability_name == "printer_probe");
    CHECK(target1.instance_id != 0);
    CHECK(target1.registration_token != 0);
    CHECK_FALSE(wizard1->is_retired());
    {
        py::gil_scoped_acquire gil;
        const auto capability = manager.get_plugin_capability(
            PluginCapabilityId{PluginCapabilityType::Calibration, "printer_probe", plugin_key}, /*only_enabled=*/true);
        REQUIRE(capability);
        CHECK(target1.instance_id == capability->instance_id());
    }

    // The idle default snapshot carries only the sanitized keys and values.
    const json snapshot = wizard1->printer_snapshot();
    std::set<std::string> keys;
    for (auto it = snapshot.begin(); it != snapshot.end(); ++it)
        keys.insert(it.key());
    const std::set<std::string> expected_keys = {"connected", "online", "ready", "busy", "agent", "model_id",
                                                 "connection", "state", "stage", "progress", "layer", "total_layers",
                                                 "temperatures", "support"};
    CHECK(keys == expected_keys);
    for (const char* sensitive : {"name", "serial", "dev_id", "address", "filename", "file", "file_name", "credentials",
                                  "token", "password", "agent_json", "printer_name"})
        CHECK_FALSE(snapshot.contains(sensitive));
    CHECK(snapshot.at("connected") == false);
    CHECK(snapshot.at("online") == false);
    CHECK(snapshot.at("ready") == false);
    CHECK(snapshot.at("busy") == false);
    CHECK(snapshot.at("agent") == "");
    CHECK(snapshot.at("model_id") == "");
    CHECK(snapshot.at("connection") == "");
    CHECK(snapshot.at("state") == "");
    CHECK(snapshot.at("stage") == 0);
    CHECK(snapshot.at("progress") == 0);
    CHECK(snapshot.at("layer") == 0);
    CHECK(snapshot.at("total_layers") == 0);
    std::set<std::string> temperature_keys;
    for (auto it = snapshot.at("temperatures").begin(); it != snapshot.at("temperatures").end(); ++it)
        temperature_keys.insert(it.key());
    CHECK(temperature_keys == std::set<std::string>{"nozzles", "bed", "chamber"});
    CHECK(snapshot.at("temperatures").at("nozzles").is_array());
    CHECK(snapshot.at("temperatures").at("nozzles").empty());
    CHECK(snapshot.at("temperatures").at("bed").at("current").is_null());
    CHECK(snapshot.at("temperatures").at("bed").at("target").is_null());
    CHECK(snapshot.at("temperatures").at("chamber").at("current").is_null());
    std::set<std::string> support_keys;
    for (auto it = snapshot.at("support").begin(); it != snapshot.at("support").end(); ++it)
        support_keys.insert(it.key());
    CHECK(support_keys == std::set<std::string>{"pa_calibration", "flow_calibration", "auto_recovery_step_loss",
                                                "motor_noise_calibration", "layer_num", "ams", "multi_extruder"});
    CHECK(wizard1->refresh_printer_snapshot(nullptr, false) == snapshot);

    // A populated printer is reduced to the sanitized fields, and AMS presence follows HasAms().
    MachineObject printer(nullptr, nullptr, "Secret Printer Name", "serial-secret", "192.0.2.10");
    printer.dev_connection_type     = "lan";
    printer.printer_agent_id        = "bbl";
    printer.printer_type            = "X1 Carbon";
    printer.print_status            = "RUNNING";
    printer.mc_print_stage          = 3;
    printer.mc_print_percent        = 42;
    printer.curr_layer              = 5;
    printer.total_layers            = 20;
    printer.is_support_pa_calibration         = true;
    printer.is_support_flow_calibration       = true;
    printer.is_support_auto_recovery_step_loss = true;
    printer.is_support_motor_noise_cali       = true;
    printer.is_support_layer_num              = true;
    const json without_ams = wizard1->refresh_printer_snapshot(&printer, false);
    CHECK(without_ams.at("connected") == true);
    CHECK(without_ams.at("model_id") == "X1 Carbon");
    CHECK(without_ams.at("connection") == "lan");
    CHECK(without_ams.at("state") == "RUNNING");
    CHECK(without_ams.at("stage") == 3);
    CHECK(without_ams.at("progress") == 42);
    CHECK(without_ams.at("layer") == 5);
    CHECK(without_ams.at("total_layers") == 20);
    CHECK(without_ams.at("support").at("pa_calibration") == true);
    CHECK(without_ams.at("support").at("flow_calibration") == true);
    CHECK(without_ams.at("support").at("auto_recovery_step_loss") == true);
    CHECK(without_ams.at("support").at("motor_noise_calibration") == true);
    CHECK(without_ams.at("support").at("layer_num") == true);
    CHECK(without_ams.at("support").at("ams") == false);
    CHECK(wizard1->printer_snapshot() == without_ams);
    const std::string snapshot_text = without_ams.dump();
    CHECK(snapshot_text.find("Secret Printer Name") == std::string::npos);
    CHECK(snapshot_text.find("serial-secret") == std::string::npos);
    CHECK(snapshot_text.find("192.0.2.10") == std::string::npos);

    printer.GetFilaSystem()->GetAmsList().emplace("0", new DevAms("0", 0, DevAms::AMS));
    const json with_ams = wizard1->refresh_printer_snapshot(&printer, false);
    CHECK(with_ams.at("support").at("ams") == true);
    CHECK(with_ams.at("support").at("pa_calibration") == true);
    CHECK(with_ams != without_ams);
    CHECK(wizard1->printer_snapshot() == with_ams);

    std::string html;
    REQUIRE(GUI::load_printer_calibration_ui(target1, html, error));
    CHECK(error.empty());
    CHECK(html == "<html>printer page</html>");

    const json printer_state = {{"connected", true}, {"state", "printing"}};
    json       response;
    REQUIRE(GUI::dispatch_printer_calibration_message(target1, json{{"cmd", "ping"}}, printer_state, response, error));
    CHECK(error.empty());
    CHECK(response.at("version") == 1);
    CHECK(response.at("echo") == json{{"cmd", "ping"}});
    CHECK(response.at("printer") == printer_state);

    // An idle page holds no hook or admission: disabling and reconciling succeeds while it exists,
    // and the stale target is rejected with a clear error.
    REQUIRE(manager.set_capability_enabled(
        PluginCapabilityId{PluginCapabilityType::Calibration, "printer_probe", plugin_key}, false));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(registry.find(id) == nullptr);
    error.clear();
    CHECK_FALSE(GUI::load_printer_calibration_ui(target1, html, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("unavailable"));
    response = 42;
    error.clear();
    CHECK_FALSE(GUI::dispatch_printer_calibration_message(target1, json{{"cmd", "ping"}}, printer_state, response, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("unavailable"));
    CHECK(response.is_null());

    // Re-enabling the same capability instance creates a new registry entry and registration token;
    // the retained old target is rejected instead of being redirected to the replacement.
    REQUIRE(manager.set_capability_enabled(
        PluginCapabilityId{PluginCapabilityType::Calibration, "printer_probe", plugin_key}, true));
    GUI::reconcile_plugin_calibrations(plugin_key);
    const GUI::CalibrationEntryHandle entry2 = registry.find(id);
    REQUIRE(entry2 != nullptr);
    CHECK(entry2 != entry);
    std::unique_ptr<GUI::PrinterCalibrationPluginWizard> wizard2 = make_plugin_wizard(entry2, &parent);
    REQUIRE(wizard2 != nullptr);
    const GUI::PrinterCalibrationPluginTarget target2 = wizard2->target();
    CHECK(target2.instance_id == target1.instance_id);
    CHECK(target2.registration_token != target1.registration_token);
    response = 42;
    error.clear();
    CHECK_FALSE(GUI::dispatch_printer_calibration_message(target1, json{{"cmd", "ping"}}, printer_state, response, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("registration changed"));
    CHECK(response.is_null());
    error.clear();
    CHECK_FALSE(GUI::load_printer_calibration_ui(target1, html, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("registration changed"));
    REQUIRE(GUI::dispatch_printer_calibration_message(target2, json{{"cmd", "ping"}}, printer_state, response, error));
    CHECK(response.at("version") == 1);

    wizard1->retire();
    CHECK(wizard1->is_retired());

    // Unloading is allowed while the idle pages exist; a retained entry still builds a non-null
    // host-owned wizard, and every page dispatch then fails as unavailable.
    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(registry.find(id) == nullptr);
    std::unique_ptr<GUI::PrinterCalibrationPluginWizard> stale_wizard = make_plugin_wizard(entry2, &parent);
    REQUIRE(stale_wizard != nullptr);
    CHECK(stale_wizard->target().registration_token == target2.registration_token);
    CHECK(stale_wizard->target().instance_id == target2.instance_id);
    error.clear();
    CHECK_FALSE(GUI::load_printer_calibration_ui(stale_wizard->target(), html, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("unavailable"));
    response = 42;
    error.clear();
    CHECK_FALSE(GUI::dispatch_printer_calibration_message(stale_wizard->target(), json{{"cmd", "ping"}}, printer_state, response, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("unavailable"));
    CHECK(response.is_null());

    // Reloading the same plugin ID with changed metadata and behavior creates a new instance and
    // token; the old target must not redirect to the new capability.
    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, plugin_key,
        TestCalibrationPlugins::printer_calibration_plugin_source(
            "printer_probe", "Reloaded Printer", "return \"<html>reloaded page</html>\"",
            "return {\"version\": 2}"));
    error.clear();
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("reload error: " << error);
    CHECK(error.empty());
    GUI::reconcile_plugin_calibrations(plugin_key);
    const GUI::CalibrationEntryHandle entry3 = registry.find(id);
    REQUIRE(entry3 != nullptr);
    CHECK(entry3 != entry2);
    CHECK(entry3->panel_label == "Reloaded Printer");
    std::unique_ptr<GUI::PrinterCalibrationPluginWizard> wizard3 = make_plugin_wizard(entry3, &parent);
    REQUIRE(wizard3 != nullptr);
    const GUI::PrinterCalibrationPluginTarget target3 = wizard3->target();
    CHECK(target3.registration_token != target2.registration_token);
    CHECK(target3.instance_id != target2.instance_id);
    response = 42;
    error.clear();
    CHECK_FALSE(GUI::dispatch_printer_calibration_message(target2, json{{"cmd", "ping"}}, printer_state, response, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("registration changed"));
    CHECK(response.is_null());
    error.clear();
    CHECK_FALSE(GUI::load_printer_calibration_ui(target2, html, error));
    CHECK_THAT(error, Catch::Matchers::ContainsSubstring("registration changed"));
    REQUIRE(GUI::load_printer_calibration_ui(target3, html, error));
    CHECK(html == "<html>reloaded page</html>");
    REQUIRE(GUI::dispatch_printer_calibration_message(target3, json{{"cmd", "ping"}}, printer_state, response, error));
    CHECK(response.at("version") == 2);

    // An active capability hook lease refuses disable and unload until it ends.
    const PluginCapabilityId current_id{PluginCapabilityType::Calibration, "printer_probe", plugin_key};
    auto                     lease = manager.begin_capability_hook(current_id, target3.instance_id);
    REQUIRE(lease.has_value());
    CHECK_FALSE(manager.set_capability_enabled(current_id, false));
    CHECK_FALSE(manager.unload_plugin(plugin_key));
    CHECK(manager.is_plugin_loaded(plugin_key));
    manager.end_capability_hook(*lease);
    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(registry.find(id) == nullptr);
}

TEST_CASE("Plugin calibrations enter and leave the shared calibration registry with their capability", "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-registry");

    const std::string plugin_key = "Calibration_Registry_Probe";
    const auto        plugin_dir = data_dir_guard.plugins_dir() / plugin_key;
    boost::filesystem::create_directories(plugin_dir);
    {
        std::ofstream out((plugin_dir / (plugin_key + ".py")).string(), std::ios::binary);
        out << make_calibration_plugin_source();
    }

    PluginManager& manager = PluginManager::instance();
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    const ScopedPluginCalibrationEntries registry_cleanup(plugin_key);
    const std::string                     id = "plugin:" + plugin_key + "/probe_calibration";

    // Startup reconciliation also covers a plugin that was already loaded when the GUI wired the
    // plugin callbacks. Running it twice must not duplicate the entry.
    GUI::reconcile_all_plugin_calibrations();
    GUI::reconcile_all_plugin_calibrations();

    GUI::CalibrationEntryHandle entry = GUI::calibration_registry().find(id);
    REQUIRE(entry != nullptr);
    CHECK(entry->provider == plugin_key);
    CHECK(entry->menu_label == "Probe calibration");
    CHECK(entry->tooltip == "Plugin calibration");
    CHECK_FALSE(entry->translate_metadata);
    CHECK(entry->menu_group == "plugin");
    REQUIRE(entry->calibration != nullptr);
    CHECK_FALSE(entry->calibration->open_ui(nullptr, nullptr, entry, nullptr));

    // The registry holds the identity-resolving adapter, never the Python capability object.
    CHECK(dynamic_cast<const CalibrationPluginCapability*>(entry->calibration.get()) == nullptr);
    CHECK(entry->calibration->id() == id);
    CHECK(entry->calibration->provider() == plugin_key);
    CHECK_FALSE(entry->calibration->supports_mode(CalibMode::Calib_Temp_Tower));

    const std::optional<GUI::CalibrationSession> session = GUI::find_calibration_session(id);
    REQUIRE(session.has_value());
    CHECK(session->target == GUI::CalibrationSessionTarget::Dialog);

    const Calib_Params defaults = entry->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false);
    CHECK_THAT(defaults.start, Catch::Matchers::WithinAbs(220.0, 1e-9));
    CHECK_THAT(defaults.end, Catch::Matchers::WithinAbs(190.0, 1e-9));
    CHECK_THAT(defaults.step, Catch::Matchers::WithinAbs(5.0, 1e-9));

    std::vector<GUI::PluginCalibrationEntry> listed = GUI::list_plugin_calibrations();
    const auto listed_entry = std::find_if(listed.begin(), listed.end(),
                                           [&id](const GUI::PluginCalibrationEntry& item) { return item.id == id; });
    REQUIRE(listed_entry != listed.end());
    CHECK(listed_entry->provider == plugin_key);
    CHECK(listed_entry->label == "Probe calibration");
    CHECK_THAT(listed_entry->defaults.at("start").get<double>(), Catch::Matchers::WithinAbs(220.0, 1e-9));

    // Disabling the capability removes its entry; enabling it registers the entry again.
    REQUIRE(manager.set_capability_enabled(PluginCapabilityId{PluginCapabilityType::Calibration, "probe_calibration", plugin_key}, false));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(GUI::calibration_registry().find(id) == nullptr);

    REQUIRE(manager.set_capability_enabled(PluginCapabilityId{PluginCapabilityType::Calibration, "probe_calibration", plugin_key}, true));
    GUI::reconcile_plugin_calibrations(plugin_key);
    entry = GUI::calibration_registry().find(id);
    REQUIRE(entry != nullptr);

    // Unloading removes the entry. A handle retained across the unload still exists, but the adapter
    // does not call into the gone plugin: it resolves no capability and supplies neutral defaults.
    REQUIRE(manager.unload_plugin(plugin_key));
    REQUIRE(entry->calibration != nullptr);
    const Calib_Params stale = entry->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false);
    CHECK_THAT(stale.start, Catch::Matchers::WithinAbs(0.0, 1e-9));

    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(GUI::calibration_registry().find(id) == nullptr);
    listed = GUI::list_plugin_calibrations();
    CHECK(std::none_of(listed.begin(), listed.end(),
                       [&id](const GUI::PluginCalibrationEntry& item) { return item.id == id; }));

    // A reload registers the calibration again, under the same identity.
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("reload error: " << error);
    CHECK(error.empty());
    manager.set_capability_enabled(PluginCapabilityId{PluginCapabilityType::Calibration, "probe_calibration", plugin_key}, true);
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(GUI::calibration_registry().find(id) != nullptr);

    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(GUI::calibration_registry().find(id) == nullptr);
}

TEST_CASE("CalibParams defaults to linear flow and exposes flow_pass with JSON pass validation", "[PluginCalibration][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    {
        py::gil_scoped_acquire gil;
        py::module_ orca = import_orca_module();
        py::object calibration = orca.attr("calibration");
        py::object params_class = calibration.attr("CalibParams");

        py::object params = params_class();
        CHECK(params.attr("is_linear").cast<bool>());
        CHECK(params.attr("flow_pass").cast<int>() == 1);
        CHECK_FALSE(py::hasattr(params, "pass"));

        params.attr("is_linear") = false;
        CHECK_FALSE(params.attr("is_linear").cast<bool>());
        params.attr("flow_pass") = 2;
        CHECK(params.attr("flow_pass").cast<int>() == 2);

        for (int invalid : {0, 3}) {
            INFO(invalid);
            try {
                params.attr("flow_pass") = invalid;
                FAIL("flow_pass accepted " << invalid);
            } catch (const py::error_already_set& error) {
                CHECK(std::string(error.what()).find("flow_pass must be 1 or 2") != std::string::npos);
            }
        }
        CHECK_THROWS_AS(py::setattr(params, "pass", py::int_(2)), py::error_already_set);
    }

    Calib_Params parsed;
    std::string error;
    REQUIRE(calibration_params_from_json({{"pass", 1}}, parsed, error));
    CHECK(parsed.pass == 1);
    REQUIRE(calibration_params_from_json({{"pass", 2}}, parsed, error));
    CHECK(parsed.pass == 2);

    const json encoded = calibration_params_to_json(parsed);
    CHECK(encoded.at("pass") == 2);
    CHECK_FALSE(encoded.contains("flow_pass"));

    for (int invalid : {0, 3}) {
        INFO(invalid);
        CHECK_FALSE(calibration_params_from_json({{"pass", invalid}}, parsed, error));
        CHECK(error.find("pass must be 1 or 2") != std::string::npos);
    }
    CHECK_FALSE(calibration_params_from_json({{"flow_pass", 1}}, parsed, error));
    CHECK(error.find("unknown calibration parameter") != std::string::npos);
    CHECK(error.find("flow_pass") != std::string::npos);

    Calib_Params explicit_non_linear;
    explicit_non_linear.is_linear = true;
    REQUIRE(calibration_params_from_json({{"is_linear", false}}, explicit_non_linear, error));
    CHECK_FALSE(explicit_non_linear.is_linear);
}

TEST_CASE("A calibration plugin's flow defaults keep linear YOLO and explicit non-linear choices", "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-flow");
    PluginManager& manager = PluginManager::instance();

    const std::string linear_key    = "Calibration_Flow_Linear";
    const std::string nonlinear_key = "Calibration_Flow_Nonlinear";
    const ScopedPluginCalibrationEntries linear_cleanup(linear_key);
    const ScopedPluginCalibrationEntries nonlinear_cleanup(nonlinear_key);

    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, linear_key,
        TestCalibrationPlugins::calibration_plugin_source(
            "flow_default", "Flow default", "params.mode = \"flow_ratio\"", "return \"\"", "pass"));
    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, nonlinear_key,
        TestCalibrationPlugins::calibration_plugin_source(
            "flow_nonlinear", "Flow nonlinear",
            "params.mode = \"flow_ratio\"\n        params.is_linear = False\n        params.flow_pass = 2\n        params.pattern = \"monotonic\"",
            "return \"\"", "pass"));
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, linear_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());
    REQUIRE(load_and_wait(manager, nonlinear_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    GUI::reconcile_plugin_calibrations(linear_key);
    GUI::reconcile_plugin_calibrations(nonlinear_key);

    const GUI::CalibrationEntryHandle linear = GUI::calibration_registry().find("plugin:" + linear_key + "/flow_default");
    REQUIRE(linear != nullptr);
    const Calib_Params linear_defaults = linear->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false);
    CHECK(linear_defaults.is_linear);
    CHECK(linear_defaults.pass == 1);
    CHECK(linear_defaults.pattern == ipArchimedeanChords);

    const GUI::CalibrationEntryHandle nonlinear = GUI::calibration_registry().find("plugin:" + nonlinear_key + "/flow_nonlinear");
    REQUIRE(nonlinear != nullptr);
    const Calib_Params nonlinear_defaults = nonlinear->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false);
    CHECK_FALSE(nonlinear_defaults.is_linear);
    CHECK(nonlinear_defaults.pass == 2);
    CHECK(nonlinear_defaults.pattern == ipMonotonic);

    // The same values the automation listing exposes for each entry.
    const std::vector<GUI::PluginCalibrationEntry> listed = GUI::list_plugin_calibrations();
    const auto linear_listed = std::find_if(listed.begin(), listed.end(),
                                            [&linear](const GUI::PluginCalibrationEntry& item) { return item.id == linear->id; });
    REQUIRE(linear_listed != listed.end());
    CHECK(linear_listed->defaults.at("is_linear") == true);
    CHECK(linear_listed->defaults.at("pass") == 1);
    CHECK(linear_listed->defaults.at("pattern") == "archimedeanchords");
    const auto nonlinear_listed = std::find_if(listed.begin(), listed.end(),
                                               [&nonlinear](const GUI::PluginCalibrationEntry& item) { return item.id == nonlinear->id; });
    REQUIRE(nonlinear_listed != listed.end());
    CHECK(nonlinear_listed->defaults.at("is_linear") == false);
    CHECK(nonlinear_listed->defaults.at("pass") == 2);
    CHECK(nonlinear_listed->defaults.at("pattern") == "monotonic");

    REQUIRE(manager.unload_plugin(linear_key));
    REQUIRE(manager.unload_plugin(nonlinear_key));
    GUI::reconcile_plugin_calibrations(linear_key);
    GUI::reconcile_plugin_calibrations(nonlinear_key);
}

TEST_CASE("Plugin calibration entries keep literal labels and form one menu group after the built-ins", "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-labels");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key  = "Calibration_Label_Probe";
    const std::string fallback_key = "Calibration_Label_Fallback";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    const ScopedPluginCalibrationEntries fallback_cleanup(fallback_key);
    const std::string literal_label = "Probe & Co α";

    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, plugin_key,
        TestCalibrationPlugins::calibration_plugin_source("label_probe", literal_label));
    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, fallback_key,
        TestCalibrationPlugins::calibration_plugin_source("fallback_probe", ""));
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());
    REQUIRE(load_and_wait(manager, fallback_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    GUI::reconcile_all_plugin_calibrations();
    GUI::reconcile_all_plugin_calibrations();

    const std::string id = "plugin:" + plugin_key + "/label_probe";
    const GUI::CalibrationEntryHandle entry = GUI::calibration_registry().find(id);
    REQUIRE(entry != nullptr);
    CHECK(entry->id == id);
    CHECK(entry->provider == plugin_key);
    CHECK(entry->menu_label == literal_label);
    CHECK(entry->tooltip == "Plugin calibration");
    CHECK(entry->menu_group == "plugin");
    CHECK_FALSE(entry->translate_metadata);
    CHECK(entry->lifetime == GUI::CalibrationSessionLifetime::Fresh);
    CHECK(entry->calibration != nullptr);
    CHECK(entry->printer_calibration == nullptr);
    CHECK(entry->device_calibration == nullptr);
    CHECK(entry->calibration->id() == id);
    CHECK(entry->calibration->provider() == plugin_key);
    CHECK_FALSE(entry->calibration->supports_mode(CalibMode::Calib_Temp_Tower));

    // An empty plugin label falls back to the capability name.
    const GUI::CalibrationEntryHandle fallback =
        GUI::calibration_registry().find("plugin:" + fallback_key + "/fallback_probe");
    REQUIRE(fallback != nullptr);
    CHECK(fallback->menu_label == "fallback_probe");
    CHECK(fallback->tooltip == "Plugin calibration");
    CHECK(fallback->menu_group == "plugin");
    CHECK_FALSE(fallback->translate_metadata);
    CHECK(fallback->lifetime == GUI::CalibrationSessionLifetime::Fresh);

    // Plugin entries append after the built-in desktop calibrations and share the plugin group; the
    // built-ins keep their own empty group.
    const std::vector<GUI::CalibrationEntryHandle> entries = GUI::calibration_registry().entries();
    auto position_of = [&entries](const std::string& wanted) {
        const auto it = std::find_if(entries.begin(), entries.end(),
                                     [&wanted](const GUI::CalibrationEntryHandle& item) { return item->id == wanted; });
        return it == entries.end() ? std::ptrdiff_t(-1) : std::ptrdiff_t(it - entries.begin());
    };
    const std::ptrdiff_t first_builtin = position_of("orca.calibration.temperature");
    const std::ptrdiff_t last_builtin  = position_of("orca.calibration.device.extrusion");
    const std::ptrdiff_t plugin_pos    = position_of(id);
    const std::ptrdiff_t fallback_pos  = position_of("plugin:" + fallback_key + "/fallback_probe");
    REQUIRE(first_builtin >= 0);
    REQUIRE(last_builtin >= 0);
    REQUIRE(plugin_pos >= 0);
    REQUIRE(fallback_pos >= 0);
    CHECK(first_builtin < last_builtin);
    CHECK(last_builtin < plugin_pos);
    CHECK(last_builtin < fallback_pos);
    for (const GUI::CalibrationEntryHandle& built_in : entries)
        if (built_in->provider == GUI::kBuiltinCalibrationProvider)
            CHECK(built_in->menu_group.empty());

    REQUIRE(manager.unload_plugin(plugin_key));
    REQUIRE(manager.unload_plugin(fallback_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    GUI::reconcile_plugin_calibrations(fallback_key);
}

TEST_CASE("Reconciliation skips unchanged plugin entries and follows enable, disable and unload", "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-reconcile");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Reconcile_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(data_dir_guard, plugin_key, make_calibration_plugin_source());
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    const std::string id = "plugin:" + plugin_key + "/probe_calibration";
    GUI::CalibrationRegistry& registry = GUI::calibration_registry();
    REQUIRE(registry.find(id) == nullptr);

    int changes = 0;
    GUI::CalibrationSubscription subscription = registry.subscribe([&changes] { ++changes; });

    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(changes == 1);
    GUI::CalibrationEntryHandle entry = registry.find(id);
    REQUIRE(entry != nullptr);
    CHECK_THAT(entry->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false).start,
               Catch::Matchers::WithinAbs(220.0, 1e-9));

    // Reconciling the same registration again keeps the registry entry and does not notify.
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(changes == 1);
    CHECK(registry.find(id) == entry);

    // Disabling removes the entry; a retained handle resolves no capability any more.
    REQUIRE(manager.set_capability_enabled(PluginCapabilityId{PluginCapabilityType::Calibration, "probe_calibration", plugin_key}, false));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(changes == 2);
    CHECK(registry.find(id) == nullptr);
    REQUIRE(entry != nullptr);
    CHECK_THAT(entry->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false).start,
               Catch::Matchers::WithinAbs(0.0, 1e-9));
    Calib_Params stale_params;
    stale_params.start = 220.0;
    stale_params.end   = 190.0;
    CHECK(entry->calibration->check(stale_params, DynamicPrintConfig{}) == CalibParamsError::Range);

    // Enabling registers a distinct entry handle again.
    REQUIRE(manager.set_capability_enabled(PluginCapabilityId{PluginCapabilityType::Calibration, "probe_calibration", plugin_key}, true));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(changes == 3);
    const GUI::CalibrationEntryHandle reenabled = registry.find(id);
    REQUIRE(reenabled != nullptr);
    CHECK(reenabled != entry);

    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(changes == 4);
    CHECK(registry.find(id) == nullptr);

    // The startup pass reconciles every loaded plugin, including one loaded before the GUI wiring.
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("reload error: " << error);
    CHECK(error.empty());
    GUI::reconcile_all_plugin_calibrations();
    CHECK(changes == 5);
    const GUI::CalibrationEntryHandle startup_entry = registry.find(id);
    REQUIRE(startup_entry != nullptr);
    GUI::reconcile_all_plugin_calibrations();
    CHECK(changes == 5);
    CHECK(registry.find(id) == startup_entry);

    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(changes == 6);
    CHECK(registry.find(id) == nullptr);
}

TEST_CASE("Reconciliation from a worker thread is skipped without a wx application", "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());
#if defined(__linux__)
    if (!std::getenv("DISPLAY") && !std::getenv("WAYLAND_DISPLAY"))
        SKIP("This test needs a display (for example, xvfb-run).");
#endif
    // wxThread::IsMain() is true for every thread until wx initializes its main thread id, so the
    // off-UI-thread path needs a minimal wx application. wxTheApp is cleared only for the worker
    // call, checking the no-application refusal too.
    if (wxTheApp == nullptr)
        wxApp::SetInstance(new wxApp);
    wxInitializer init;
    REQUIRE(init.IsOk());
    wxAppConsole* const app_instance = wxApp::GetInstance();
    REQUIRE(app_instance != nullptr);

    ScopedDataDir data_dir_guard("calibration-plugin-thread");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Thread_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(data_dir_guard, plugin_key, make_calibration_plugin_source());
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    const std::string id = "plugin:" + plugin_key + "/probe_calibration";
    wxApp::SetInstance(nullptr);
    std::thread worker([&plugin_key] { GUI::reconcile_plugin_calibrations(plugin_key); });
    worker.join();
    wxApp::SetInstance(app_instance);
    CHECK(GUI::calibration_registry().find(id) == nullptr);

    // The main thread owns the registry and reconciles it.
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(GUI::calibration_registry().find(id) != nullptr);

    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK(GUI::calibration_registry().find(id) == nullptr);
}

TEST_CASE("Retained plugin calibration handles keep their instance across removal, unload and same-ID reload",
          "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-retained");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Retained_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    const std::string id = "plugin:" + plugin_key + "/probe_calibration";

    using Catch::Matchers::WithinAbs;
    const std::string old_source = TestCalibrationPlugins::calibration_plugin_source(
        "probe_calibration", "Old & label",
        "params.start = 220.0\n        params.end = 190.0\n        params.step = 5.0\n        params.mode = \"temperature\"");
    TestCalibrationPlugins::write_plugin_file(data_dir_guard, plugin_key, old_source);
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());
    GUI::reconcile_plugin_calibrations(plugin_key);

    const GUI::CalibrationEntryHandle old_entry = GUI::calibration_registry().find(id);
    REQUIRE(old_entry != nullptr);
    const std::optional<GUI::CalibrationSession> old_session = GUI::find_calibration_session(id);
    REQUIRE(old_session.has_value());
    CHECK(old_session->target == GUI::CalibrationSessionTarget::Dialog);
    CHECK(old_session->entry == old_entry);
    CHECK(old_entry->lifetime == GUI::CalibrationSessionLifetime::Fresh);
    CHECK_FALSE(old_entry->calibration->open_ui(nullptr, nullptr, old_entry, nullptr));

    // Removing the entry leaves its handle, session and live adapter working while the capability remains loaded.
    REQUIRE(GUI::calibration_registry().remove(id));
    CHECK(GUI::calibration_registry().find(id) == nullptr);
    CHECK_FALSE(GUI::find_calibration_session(id).has_value());
    REQUIRE(old_session->entry != nullptr);
    CHECK(old_session->entry == old_entry);
    CHECK_THAT(old_session->entry->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false).start,
               WithinAbs(220.0, 1e-9));

    // Register again, then reload the same plugin ID with different metadata and defaults. The reload
    // materializes a new capability instance, so the old handle must not redirect to it.
    GUI::reconcile_plugin_calibrations(plugin_key);
    const GUI::CalibrationEntryHandle before_reload = GUI::calibration_registry().find(id);
    REQUIRE(before_reload != nullptr);
    REQUIRE(before_reload != old_entry);

    REQUIRE(manager.unload_plugin(plugin_key));
    const std::string new_source = TestCalibrationPlugins::calibration_plugin_source(
        "probe_calibration", "New & label",
        "params.start = 240.0\n        params.end = 190.0\n        params.step = 5.0\n        params.mode = \"temperature\"");
    TestCalibrationPlugins::write_plugin_file(data_dir_guard, plugin_key, new_source);
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("reload error: " << error);
    CHECK(error.empty());
    GUI::reconcile_plugin_calibrations(plugin_key);

    const GUI::CalibrationEntryHandle replacement = GUI::calibration_registry().find(id);
    REQUIRE(replacement != nullptr);
    CHECK(replacement != before_reload);
    CHECK(replacement != old_entry);
    CHECK(replacement->menu_label == "New & label");
    CHECK_THAT(replacement->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false).start,
               WithinAbs(240.0, 1e-9));

    // The retained old handles stay on their registration identity: neutral defaults, rejecting check,
    // and no resolution to the same-named replacement.
    CHECK(before_reload->menu_label == "Old & label");
    CHECK_THAT(before_reload->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false).start,
               WithinAbs(0.0, 1e-9));
    CHECK(before_reload->calibration->check(Calib_Params{}, DynamicPrintConfig{}) == CalibParamsError::Range);
    CHECK(old_session->entry == old_entry);
    CHECK_THAT(old_session->entry->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false).start,
               WithinAbs(0.0, 1e-9));
    const std::optional<GUI::CalibrationSession> new_session = GUI::find_calibration_session(id);
    REQUIRE(new_session.has_value());
    CHECK(new_session->entry == replacement);
    CHECK(new_session->entry != old_entry);

    const std::vector<GUI::PluginCalibrationEntry> listed = GUI::list_plugin_calibrations();
    const auto listed_replacement = std::find_if(listed.begin(), listed.end(),
                                                 [&id](const GUI::PluginCalibrationEntry& item) { return item.id == id; });
    REQUIRE(listed_replacement != listed.end());
    CHECK(listed_replacement->label == "New & label");
    CHECK_THAT(listed_replacement->defaults.at("start").get<double>(), WithinAbs(240.0, 1e-9));

    // Disabled or unloaded entries run no preparation and report that the entry is gone.
    const auto run_ui = [](const std::function<void()>& fn) { fn(); };
    REQUIRE(manager.set_capability_enabled(PluginCapabilityId{PluginCapabilityType::Calibration, "probe_calibration", plugin_key}, false));
    GUI::reconcile_plugin_calibrations(plugin_key);
    std::string run_error;
    bool        was_cancelled = true;
    CHECK_FALSE(GUI::run_plugin_calibration(id, json::object(), GUI::Ops::Prompts::Skip, false, run_ui, {}, run_error, &was_cancelled));
    CHECK_FALSE(was_cancelled);
    CHECK(run_error.find("not registered") != std::string::npos);

    REQUIRE(manager.set_capability_enabled(PluginCapabilityId{PluginCapabilityType::Calibration, "probe_calibration", plugin_key}, true));
    GUI::reconcile_plugin_calibrations(plugin_key);
    REQUIRE(GUI::calibration_registry().find(id) != nullptr);

    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    run_error.clear();
    was_cancelled = true;
    CHECK_FALSE(GUI::run_plugin_calibration(id, json::object(), GUI::Ops::Prompts::Skip, false, run_ui, {}, run_error, &was_cancelled));
    CHECK_FALSE(was_cancelled);
    CHECK(run_error.find("not registered") != std::string::npos);

    // A retained handle after unload no longer resolves a capability.
    CHECK_THAT(replacement->calibration->default_params(CalibMode::Calib_None, DynamicPrintConfig{}, false).start,
               WithinAbs(0.0, 1e-9));
    CHECK(replacement->calibration->check(Calib_Params{}, DynamicPrintConfig{}) == CalibParamsError::Range);
}

TEST_CASE("A plugin calibration preparation reports cancellation and failure outcomes", "[PluginCalibration][Python]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    py::gil_scoped_acquire gil;
    py::list              retained_objects;

    const auto make_capability = [&](const std::string& prepare_body) {
        py::module_ orca = import_orca_module();
        py::dict    globals;
        globals["orca"] = orca;
        py::exec(R"(
class OutcomeProbe(orca.calibration.CalibrationCapabilityBase):
    def get_name(self):
        return "outcome_probe"

    def get_label(self):
        return "Outcome probe"

    def get_default_params(self):
        return orca.calibration.CalibParams()

    def get_ui(self):
        return "<html>probe</html>"

    def prepare(self, params, host):
        )" + prepare_body + R"(

_outcome_probe = OutcomeProbe()
)",
                 globals);
        // The cast to a C++ shared_ptr does not keep the Python subclass instance alive; retain the
        // Python object for the whole test so its overrides cannot be collected mid-invocation.
        py::object python_probe = globals["_outcome_probe"];
        retained_objects.append(python_probe);
        auto capability = python_probe.cast<std::shared_ptr<CalibrationPluginCapability>>();
        if (capability) {
            capability->set_audit_plugin_key("outcome_plugin");
            capability->set_resolved_identity("outcome_probe", PluginCapabilityType::Calibration);
        }
        return capability;
    };

    const auto run = [](const std::shared_ptr<CalibrationPluginCapability>& capability, bool cancelled,
                        CalibrationRunContext context = {}) {
        context.run_ui    = [](const std::function<void()>& fn) { fn(); };
        context.cancelled = [cancelled] { return cancelled; };
        return capability->prepare_with_context(0x1000, Calib_Params{}, GUI::Ops::Prompts::Skip, context);
    };

    auto cancelled_capability = make_capability("pass");
    REQUIRE(cancelled_capability);
    CHECK(run(cancelled_capability, true) == GUI::CalibrationPrepareOutcome::Cancelled);
    CHECK(cancelled_capability->last_error() == "Calibration cancelled.");

    auto no_object_capability = make_capability("pass");
    REQUIRE(no_object_capability);
    CHECK(run(no_object_capability, false) == GUI::CalibrationPrepareOutcome::Failed);
    CHECK(no_object_capability->last_error().find("added no objects") != std::string::npos);

    auto raising_capability = make_capability("raise RuntimeError('probe failure')");
    REQUIRE(raising_capability);
    CHECK(run(raising_capability, false) == GUI::CalibrationPrepareOutcome::Failed);
    CHECK(raising_capability->last_error() == "The calibration plugin failed.");

    auto host_failure_capability = make_capability("return host.new_project('probe')");
    REQUIRE(host_failure_capability);
    CalibrationRunContext skipped_ui;
    skipped_ui.run_ui    = [](const std::function<void()>&) {};
    skipped_ui.cancelled = [] { return false; };
    CHECK(host_failure_capability->prepare_with_context(0x1000, Calib_Params{}, GUI::Ops::Prompts::Skip, skipped_ui) ==
          GUI::CalibrationPrepareOutcome::Failed);
    CHECK(host_failure_capability->last_error() == "The project could not be created.");
}

TEST_CASE("Calibration admission binds to the materialized capability instance across reloads", "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-admission");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Admission_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(data_dir_guard, plugin_key, make_calibration_plugin_source());
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    const PluginCapabilityId id{PluginCapabilityType::Calibration, "probe_calibration", plugin_key};
    auto token = std::make_shared<std::atomic<bool>>(false);
    std::uint64_t instance_id = 0;
    {
        py::gil_scoped_acquire gil;
        const auto base = manager.get_plugin_capability(id, /*only_enabled=*/true);
        REQUIRE(base);
        instance_id = base->instance_id();
    }
    REQUIRE(instance_id != 0);

    // A mismatched instance id never admits, even though the name and type match.
    CHECK_FALSE(manager.begin_calibration_admission(plugin_key, "probe_calibration", token, instance_id + 1).has_value());

    auto admission = manager.begin_calibration_admission(plugin_key, "probe_calibration", token, instance_id);
    REQUIRE(admission.has_value());
    CHECK(admission->instance_id == instance_id);
    CHECK_FALSE(manager.begin_calibration_admission(plugin_key, "probe_calibration", token, instance_id).has_value());

    // Ending with a different instance id leaves the active admission in place.
    auto foreign = *admission;
    foreign.instance_id += 1;
    manager.end_calibration_admission(foreign);
    CHECK_FALSE(manager.begin_calibration_admission(plugin_key, "probe_calibration", token, instance_id).has_value());
    manager.end_calibration_admission(*admission);

    // The historical zero instance id admits any current enabled instance.
    auto any_instance = manager.begin_calibration_admission(plugin_key, "probe_calibration", token, 0);
    REQUIRE(any_instance.has_value());
    CHECK(any_instance->instance_id == instance_id);
    manager.end_calibration_admission(*any_instance);

    // Reloading creates a new instance id; the old identity is refused.
    REQUIRE(manager.unload_plugin(plugin_key));
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("reload error: " << error);
    CHECK(error.empty());
    std::uint64_t reloaded_instance_id = 0;
    {
        py::gil_scoped_acquire gil;
        const auto base = manager.get_plugin_capability(id, /*only_enabled=*/true);
        REQUIRE(base);
        reloaded_instance_id = base->instance_id();
    }
    REQUIRE(reloaded_instance_id != instance_id);
    CHECK_FALSE(manager.begin_calibration_admission(plugin_key, "probe_calibration", token, instance_id).has_value());
    auto reloaded_admission = manager.begin_calibration_admission(plugin_key, "probe_calibration", token, reloaded_instance_id);
    REQUIRE(reloaded_admission.has_value());
    CHECK(reloaded_admission->instance_id == reloaded_instance_id);
    manager.end_calibration_admission(*reloaded_admission);

    REQUIRE(manager.unload_plugin(plugin_key));
    GUI::reconcile_plugin_calibrations(plugin_key);
    GUI::calibration_registry().remove("plugin:" + plugin_key + "/probe_calibration");
}

TEST_CASE("Built-in calibration validation delegates to the registered flow default and check", "[PluginCalibration]")
{
    const DynamicPrintConfig printer;
    const Calib_Params flow = GUI::calibration_default_params(CalibMode::Calib_Flow_Rate, printer);
    CHECK(flow.is_linear);
    CHECK(flow.pass == 1);
    CHECK(flow.pattern == ipArchimedeanChords);

    const std::shared_ptr<const GUI::ProjectCalibration> flow_calibration = GUI::find_calibration(CalibMode::Calib_Flow_Rate);
    REQUIRE(flow_calibration != nullptr);
    CHECK(flow_calibration->id() == "orca.calibration.flow_ratio");
    CHECK(flow_calibration->provider() == "orca");

    std::string error;
    CHECK(validate_builtin_calibration_params(flow, CalibMode::Calib_Flow_Rate, printer, 1, 1, error));
    CHECK(error.empty());

    Calib_Params invalid_flow = flow;
    invalid_flow.pass         = 3;
    CHECK_FALSE(validate_builtin_calibration_params(invalid_flow, CalibMode::Calib_Flow_Rate, printer, 1, 1, error));
    CHECK(error.find("flow ratio pass") != std::string::npos);

    Calib_Params temperature = GUI::calibration_default_params(CalibMode::Calib_Temp_Tower, printer);
    temperature.end          = temperature.start;
    CHECK(GUI::check_calibration_params(temperature, printer) == CalibParamsError::Range);
    CHECK_FALSE(validate_builtin_calibration_params(temperature, CalibMode::Calib_Temp_Tower, printer, 1, 1, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("Automation lists plugin calibrations from the registry and rejects unregistered preparation", "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-list");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_List_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(
        data_dir_guard, plugin_key,
        TestCalibrationPlugins::calibration_plugin_source(
            "list_probe", "List & Probe", "params.mode = \"flow_ratio\"", "return \"\"", "pass"));
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());
    GUI::reconcile_plugin_calibrations(plugin_key);

    const std::string id = "plugin:" + plugin_key + "/list_probe";
    const auto listed_of = [&id]() {
        const std::vector<GUI::PluginCalibrationEntry> all = GUI::list_plugin_calibrations();
        const auto it = std::find_if(all.begin(), all.end(),
                                     [&id](const GUI::PluginCalibrationEntry& item) { return item.id == id; });
        return it == all.end() ? std::optional<GUI::PluginCalibrationEntry>() : std::optional<GUI::PluginCalibrationEntry>(*it);
    };

    std::optional<GUI::PluginCalibrationEntry> listed = listed_of();
    REQUIRE(listed.has_value());
    CHECK(listed->provider == plugin_key);
    CHECK(listed->label == "List & Probe");
    CHECK(listed->defaults.at("is_linear") == true);
    CHECK(listed->defaults.at("pass") == 1);
    CHECK(listed->defaults.at("pattern") == "archimedeanchords");
    CHECK(listed->defaults.at("mode") == "flow_ratio");

    // Unloading before reconciliation leaves the entry listed but resolves neutral defaults, not a
    // dangling Python object; reconciliation then removes it.
    REQUIRE(manager.unload_plugin(plugin_key));
    listed = listed_of();
    REQUIRE(listed.has_value());
    CHECK(listed->defaults.at("start").get<double>() == 0.0);
    GUI::reconcile_plugin_calibrations(plugin_key);
    CHECK_FALSE(listed_of().has_value());

    // Preparing an unregistered id fails with a clear availability error and does not report cancellation.
    const auto run_ui = [](const std::function<void()>& fn) { fn(); };
    std::string run_error;
    bool        was_cancelled = true;
    CHECK_FALSE(GUI::run_plugin_calibration(id, json::object(), GUI::Ops::Prompts::Skip, false, run_ui, {}, run_error, &was_cancelled));
    CHECK_FALSE(was_cancelled);
    CHECK(run_error.find("not registered") != std::string::npos);

    run_error = "old";
    was_cancelled = true;
    CHECK_FALSE(GUI::run_plugin_calibration(id, json::object(), GUI::Ops::Prompts::Skip, false, {}, {}, run_error, &was_cancelled));
    CHECK_FALSE(was_cancelled);
    CHECK(run_error.find("no UI marshaller") != std::string::npos);
}

TEST_CASE("A capability hook lease refuses disable and unload until its metadata or preparation hook ends",
          "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-hook");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Hook_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(data_dir_guard, plugin_key, make_calibration_plugin_source());
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    const PluginCapabilityId id{PluginCapabilityType::Calibration, "probe_calibration", plugin_key};
    std::uint64_t instance_id = 0;
    {
        py::gil_scoped_acquire gil;
        const auto base = manager.get_plugin_capability(id, /*only_enabled=*/true);
        REQUIRE(base);
        instance_id = base->instance_id();
    }
    REQUIRE(instance_id != 0);

    CHECK_FALSE(manager.begin_capability_hook(id, 0).has_value());
    CHECK_FALSE(manager.begin_capability_hook(id, instance_id + 1).has_value());
    CHECK_FALSE(manager.begin_capability_hook(PluginCapabilityId{PluginCapabilityType::Calibration, "missing", plugin_key},
                                              instance_id)
                    .has_value());

    auto lease = manager.begin_capability_hook(id, instance_id);
    REQUIRE(lease.has_value());
    CHECK(lease->lease_id != 0);
    CHECK(lease->plugin_key == plugin_key);
    CHECK(lease->capability_name == "probe_calibration");
    CHECK(lease->type == PluginCapabilityType::Calibration);
    CHECK(lease->instance_id == instance_id);
    REQUIRE(lease->capability != nullptr);
    CHECK(lease->capability->instance_id() == instance_id);

    CHECK_FALSE(manager.set_capability_enabled(id, false));
    CHECK(manager.get_plugin_capability(id, /*only_enabled=*/true) != nullptr);
    CHECK_FALSE(manager.unload_plugin(plugin_key));
    CHECK(manager.is_plugin_loaded(plugin_key));
    CHECK(manager.get_plugin_capability(id, /*only_enabled=*/true) != nullptr);

    // A foreign lease id does not release the active lease.
    PluginManager::CapabilityHookLease foreign = *lease;
    foreign.lease_id += 1;
    manager.end_capability_hook(foreign);
    CHECK_FALSE(manager.set_capability_enabled(id, false));
    CHECK_FALSE(manager.unload_plugin(plugin_key));
    CHECK(manager.get_plugin_capability(id, /*only_enabled=*/true) != nullptr);

    manager.end_capability_hook(*lease);
    REQUIRE(manager.set_capability_enabled(id, false));
    CHECK_FALSE(manager.begin_capability_hook(id, instance_id).has_value());
    REQUIRE(manager.set_capability_enabled(id, true));
    REQUIRE(manager.unload_plugin(plugin_key));

    GUI::reconcile_plugin_calibrations(plugin_key);
    GUI::calibration_registry().remove("plugin:" + plugin_key + "/probe_calibration");
}

TEST_CASE("Unloading a plugin during shutdown is refused while its capability hook is active", "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-shutdown-hook");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Shutdown_Hook_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(data_dir_guard, plugin_key, make_calibration_plugin_source());
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    const PluginCapabilityId id{PluginCapabilityType::Calibration, "probe_calibration", plugin_key};
    std::uint64_t instance_id = 0;
    {
        py::gil_scoped_acquire gil;
        const auto base = manager.get_plugin_capability(id, /*only_enabled=*/true);
        REQUIRE(base);
        instance_id = base->instance_id();
    }
    REQUIRE(instance_id != 0);

    auto lease = manager.begin_capability_hook(id, instance_id);
    REQUIRE(lease.has_value());
    auto cancel_token = std::make_shared<std::atomic<bool>>(false);
    auto admission = manager.begin_calibration_admission(plugin_key, "probe_calibration", cancel_token, instance_id);
    REQUIRE(admission.has_value());

    manager.set_shutting_down();
    CHECK_FALSE(manager.unload_plugin(plugin_key));
    CHECK(manager.is_plugin_loaded(plugin_key));
    CHECK(manager.get_plugin_capability(id, /*only_enabled=*/true) != nullptr);
    // The active calibration admission has its cancellation requested separately.
    CHECK(cancel_token->load());

    manager.end_calibration_admission(*admission);
    manager.end_capability_hook(*lease);
    REQUIRE(manager.unload_plugin(plugin_key));
    CHECK_FALSE(manager.is_plugin_loaded(plugin_key));

    GUI::reconcile_plugin_calibrations(plugin_key);
    GUI::calibration_registry().remove("plugin:" + plugin_key + "/probe_calibration");
}

TEST_CASE("Unloading a plugin during shutdown is refused while a calibration admission is active", "[PluginCalibration][Plugin]")
{
    ScopedPluginManager plugin_system; // declared first: destroyed last
    if (!plugin_system.initialized)
        SKIP("Bundled Python interpreter unavailable: " + PythonInterpreter::instance().last_error());

    ScopedDataDir data_dir_guard("calibration-plugin-shutdown-admission");
    PluginManager& manager = PluginManager::instance();

    const std::string plugin_key = "Calibration_Shutdown_Admission_Probe";
    const ScopedPluginCalibrationEntries cleanup(plugin_key);
    TestCalibrationPlugins::write_plugin_file(data_dir_guard, plugin_key, make_calibration_plugin_source());
    manager.discover_plugins(/*async=*/false, /*clear=*/true);

    std::string error;
    REQUIRE(load_and_wait(manager, plugin_key, error));
    INFO("load error: " << error);
    CHECK(error.empty());

    const PluginCapabilityId id{PluginCapabilityType::Calibration, "probe_calibration", plugin_key};
    std::uint64_t instance_id = 0;
    {
        py::gil_scoped_acquire gil;
        const auto base = manager.get_plugin_capability(id, /*only_enabled=*/true);
        REQUIRE(base);
        instance_id = base->instance_id();
    }
    REQUIRE(instance_id != 0);

    auto cancel_token = std::make_shared<std::atomic<bool>>(false);
    auto admission = manager.begin_calibration_admission(plugin_key, "probe_calibration", cancel_token, instance_id);
    REQUIRE(admission.has_value());

    manager.set_shutting_down();
    CHECK_FALSE(manager.unload_plugin(plugin_key));
    CHECK(manager.is_plugin_loaded(plugin_key));
    CHECK(manager.get_plugin_capability(id, /*only_enabled=*/true) != nullptr);
    CHECK(cancel_token->load());

    manager.end_calibration_admission(*admission);
    REQUIRE(manager.unload_plugin(plugin_key));
    CHECK_FALSE(manager.is_plugin_loaded(plugin_key));

    GUI::reconcile_plugin_calibrations(plugin_key);
    GUI::calibration_registry().remove("plugin:" + plugin_key + "/probe_calibration");
}
