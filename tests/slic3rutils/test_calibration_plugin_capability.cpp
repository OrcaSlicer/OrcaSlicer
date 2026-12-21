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
#include <slic3r/GUI/CalibrationInterface.hpp>
#include <slic3r/GUI/CalibrationRegistry.hpp>
#include <slic3r/GUI/Operations/Outcome.hpp>
#include <slic3r/GUI/Operations/PluginOps.hpp>
#include <slic3r/GUI/PluginCalibrationBridge.hpp>
#include <stdexcept>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>
#include <wx/app.h>
#include <wx/init.h>

#include "catch2/matchers/catch_matchers.hpp"
#include "catch2/catch_message.hpp"
#include "libslic3r/PrintConfig.hpp"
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
