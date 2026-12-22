#pragma once

#include <boost/filesystem.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/system/error_code.hpp>

#include <chrono>
#include <ctime>
#include <fstream>
#include <string>
#include <utility>

#include <nlohmann/json.hpp>

#include "plugin_test_utils.hpp"
#include "slic3r/GUI/CalibrationRegistry.hpp"
#include "slic3r/plugin/PluginManager.hpp"

namespace Slic3r { namespace TestCalibrationPlugins {

// The plugin system and interpreter are process-wide. Declare this first in a test so it is destroyed
// last; the GIL guard is declared after it and released before shutdown.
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

inline std::string python_string(const std::string& value) { return nlohmann::json(value).dump(); }

// A minimal calibration plugin whose defaults, check and prepare body the test supplies. The setup
// lines and method bodies are inserted with their leading indentation already applied to the first
// line; continuation lines carry their own eight spaces.
inline std::string calibration_plugin_source(
    const std::string& capability_name = "probe_calibration",
    const std::string& label           = "Probe calibration",
    const std::string& setup = "params.start = 220.0\n        params.end = 190.0\n        params.step = 5.0\n        params.mode = \"temperature\"",
    const std::string& check_body = "return \"\" if params.start > params.end else \"start must be above end\"",
    const std::string& prepare_body = "return host.temperature(params)")
{
    return std::string(R"PY(# /// script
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
        return )PY") + python_string(capability_name) + R"PY(

    def get_label(self):
        return )PY" + python_string(label) + R"PY(

    def get_default_params(self):
        params = orca.calibration.CalibParams()
        )PY" + setup + R"PY(
        return params

    def check_params(self, params):
        )PY" + check_body + R"PY(

    def get_ui(self):
        return "<html>probe</html>"

    def prepare(self, params, host):
        )PY" + prepare_body + R"PY(


@orca.plugin
class ProbePackage(orca.base):
    def register_capabilities(self):
        orca.register_capability(Probe)
)PY";
}

// A minimal printer-hosted calibration plugin fixture. get_ui_body and on_message_body are raw
// Python method bodies whose first line is indented by the caller helper; continuation lines carry
// their own eight spaces. An empty on_message_body omits the optional override.
inline std::string printer_calibration_plugin_source(
    const std::string& capability_name = "printer_probe",
    const std::string& label           = "Printer probe",
    const std::string& get_ui_body     = "return \"<html>printer probe</html>\"",
    const std::string& on_message_body = "return {\"echo\": message}",
    const std::string& extra_methods   = "")
{
    std::string source = R"PY(# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# name = "Printer Calibration Probe"
# description = "Minimal printer calibration capability fixture"
# author = "tests"
# version = "1.0.0"
# ///
import orca


class PrinterProbe(orca.calibration.PrinterCalibrationCapabilityBase):
    def get_name(self):
        return )PY" + python_string(capability_name) + R"PY(

    def get_label(self):
        return )PY" + python_string(label) + R"PY(

    def get_ui(self):
        )PY" + get_ui_body + R"PY(
)PY";
    if (!on_message_body.empty())
        source += "    def on_message(self, message, printer):\n        " + on_message_body + "\n";
    source += extra_methods;
    source += R"PY(

@orca.plugin
class PrinterProbePackage(orca.base):
    def register_capabilities(self):
        orca.register_capability(PrinterProbe)
)PY";
    return source;
}

// A mixed plugin registering one desktop and one printer-hosted calibration capability. The
// printer class overrides get_default_config so the inherited config hooks can be exercised on a
// materialized capability.
inline std::string mixed_calibration_plugin_source(
    const std::string& desktop_name     = "desktop_probe",
    const std::string& desktop_label    = "Desktop probe",
    const std::string& printer_name     = "printer_probe",
    const std::string& printer_label    = "Printer probe",
    const std::string& printer_ui_body  = "return \"<html>printer probe</html>\"",
    const std::string& printer_on_message_body = "return {\"echo\": message}")
{
    return std::string(R"PY(# /// script
# requires-python = ">=3.12"
#
# [tool.orcaslicer.plugin]
# name = "Mixed Calibration Probe"
# description = "Desktop and printer calibration capability fixture"
# author = "tests"
# version = "1.0.0"
# ///
import orca


class DesktopProbe(orca.calibration.CalibrationCapabilityBase):
    def get_name(self):
        return )PY") + python_string(desktop_name) + R"PY(

    def get_label(self):
        return )PY" + python_string(desktop_label) + R"PY(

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
        return "<html>desktop probe</html>"

    def prepare(self, params, host):
        return host.temperature(params)


class PrinterProbe(orca.calibration.PrinterCalibrationCapabilityBase):
    def get_name(self):
        return )PY" + python_string(printer_name) + R"PY(

    def get_label(self):
        return )PY" + python_string(printer_label) + R"PY(

    def get_ui(self):
        )PY" + printer_ui_body + R"PY(

    def get_default_config(self):
        return {"mode": "fast"}

    def on_message(self, message, printer):
        )PY" + printer_on_message_body + R"PY(


@orca.plugin
class MixedProbePackage(orca.base):
    def register_capabilities(self):
        orca.register_capability(DesktopProbe)
        orca.register_capability(PrinterProbe)
)PY";
}

inline void write_plugin_file(const ScopedDataDir& data_dir, const std::string& plugin_key, const std::string& source)
{
    const auto plugin_dir = data_dir.plugins_dir() / plugin_key;
    boost::filesystem::create_directories(plugin_dir);
    // A test that rewrites a plugin within the same second would otherwise hit Python's mtime+size
    // bytecode cache (the interpreter keeps it under its startup data directory) for same-length
    // sources. Advance the file's timestamp past the previous write.
    boost::system::error_code ec;
    boost::filesystem::remove_all(plugin_dir / "__pycache__", ec);
    const auto source_path = plugin_dir / (plugin_key + ".py");
    std::time_t next_write = std::time(nullptr) + 10;
    if (const std::time_t previous = boost::filesystem::last_write_time(source_path, ec); !ec && previous >= next_write)
        next_write = previous + 10;
    {
        std::ofstream out(source_path.string(), std::ios::binary);
        out << source;
    }
    boost::filesystem::last_write_time(source_path, next_write, ec);
}

inline bool load_plugin_and_wait(PluginManager& manager, const std::string& plugin_key, std::string& error)
{
    manager.load_plugin(plugin_key, /*skip_deps=*/true);
    return manager.wait_for_plugin_load(plugin_key, std::chrono::seconds(120), error);
}

}} // namespace Slic3r::TestCalibrationPlugins
