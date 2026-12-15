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

#include "catch2/matchers/catch_matchers.hpp"
#include "catch2/catch_message.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "slic3r/plugin/PythonInterpreter.hpp"
#include "slic3r/plugin/PythonPluginBridge.hpp"
#include "slic3r/plugin/PythonPluginInterface.hpp"
#include "slic3r/plugin/PluginManager.hpp"
#include "slic3r/plugin/pluginTypes/calibration/CalibrationPluginCapability.hpp"
#include "slic3r/plugin/pluginTypes/calibration/CalibrationPluginParameters.hpp"

#include "plugin_test_utils.hpp"

namespace py = pybind11;
using namespace Slic3r;
using json = nlohmann::json;

namespace {

// The plugin system and interpreter are process-wide. Declare this first in a test so it is
// destroyed last; the GIL guard is declared after it and released before shutdown.
struct ScopedPluginManager
{
    ScopedDataDir python_data_dir{"calibration-plugin-python"};
    bool initialized = PluginManager::instance().initialize();

    ~ScopedPluginManager() { PluginManager::instance().shutdown(); }
};

// Removes any registry entries a failed test left behind, so a later test never sees this plugin's
// calibrations as pre-existing state.
struct ScopedPluginCalibrationEntries
{
    explicit ScopedPluginCalibrationEntries(std::string plugin_key) : plugin_key(std::move(plugin_key)) {}

    ~ScopedPluginCalibrationEntries()
    {
        for (const auto& entry : GUI::calibration_registry().entries())
            if (entry->provider == plugin_key)
                GUI::calibration_registry().remove(entry->id);
    }

    std::string plugin_key;
};

py::module_ import_orca_module()
{
    (void) PythonPluginBridge::instance();
    return py::module_::import("orca");
}

std::string make_calibration_plugin_source()
{
    return R"PY(# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# name = "Calibration Probe"
# description = "Minimal calibration capability fixture"
# author = "tests"
# version = "1.0.0"
# ///
import orca


class Probe(orca.calibration.CalibrationCapabilityBase):
    def get_name(self):
        return "probe_calibration"

    def get_label(self):
        return "Probe calibration"

    def get_default_params(self):
        params = orca.calibration.CalibParams()
        params.start = 220.0
        params.end = 190.0
        params.step = 5.0
        params.mode = "temperature"
        return params

    def check_params(self, params):
        return "" if params.start > params.end else "start must be above end"

    def get_ui(self):
        return "<html>probe</html>"

    def prepare(self, params, host):
        return host.temperature(params)


@orca.plugin
class ProbePackage(orca.base):
    def register_capabilities(self):
        orca.register_capability(Probe)
)PY";
}

bool load_and_wait(PluginManager& manager, const std::string& plugin_key, std::string& error)
{
    manager.load_plugin(plugin_key, /*skip_deps=*/true);
    return manager.wait_for_plugin_load(plugin_key, std::chrono::seconds(120), error);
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
    CHECK_FALSE(entry->calibration->open_ui(nullptr, nullptr, GUI::CalibrationSessionLifetime::Fresh, nullptr));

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
