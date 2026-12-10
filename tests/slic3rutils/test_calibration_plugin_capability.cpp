#include <catch2/catch_test_macros.hpp>
#include <pybind11/gil.h>
#include <pybind11/pybind11.h>
#include <pybind11/pytypes.h>

#include <memory>
#include <stdexcept>
#include <string>

#include <nlohmann/json.hpp>

#include "slic3r/plugin/PythonPluginInterface.hpp"
#include "slic3r/plugin/pluginTypes/calibration/CalibrationPluginCapability.hpp"
#include "python_test_support.hpp"

namespace py = pybind11;
using namespace Slic3r;
using json = nlohmann::json;

TEST_CASE("Calibration capability-type strings round-trip", "[PluginCalibration]")
{
    CHECK(plugin_capability_type_to_string(PluginCapabilityType::Calibration) == "calibration");
    CHECK(plugin_capability_type_display_name(PluginCapabilityType::Calibration) == "Calibration");
    CHECK(plugin_capability_type_from_string("calibration") == PluginCapabilityType::Calibration);
    CHECK(plugin_capability_type_from_string("CALIBRATION") == PluginCapabilityType::Calibration);
}

TEST_CASE("Calibration capability identity is provider UUID plus local id", "[PluginCalibration]")
{
    std::string error;
    const std::string valid = "550e8400-e29b-41d4-a716-446655440000/flow_sweep";

    CHECK(is_valid_calibration_capability_name(valid, error));
    CHECK(error.empty());
    CHECK(is_valid_calibration_capability_name("550e8400-e29b-41d4-a716-446655440000/flow.sweep", error));

    // A missing provider, a non-UUID provider and an empty local id are all rejected.
    CHECK_FALSE(is_valid_calibration_capability_name("flow_sweep", error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(is_valid_calibration_capability_name("not-a-uuid/flow_sweep", error));
    CHECK_FALSE(is_valid_calibration_capability_name("550e8400-e29b-41d4-a716-446655440000/", error));

    // Provider identity is exact and canonical: uppercase hex would be a different string and could
    // collide with the lowercase form under exact matching.
    CHECK_FALSE(is_valid_calibration_capability_name("550E8400-E29B-41D4-A716-446655440000/flow.sweep", error));
    CHECK_FALSE(error.empty());
    CHECK_FALSE(is_valid_calibration_capability_name("550e8400-E29B-41d4-a716-446655440000/flow_sweep", error));

    // Exactly one separator, and the local id cannot smuggle whitespace or the preset delimiter.
    CHECK_FALSE(is_valid_calibration_capability_name("550e8400-e29b-41d4-a716-446655440000/flow/sweep", error));
    CHECK_FALSE(is_valid_calibration_capability_name("550e8400-e29b-41d4-a716-446655440000/flow sweep", error));
    CHECK_FALSE(is_valid_calibration_capability_name("550e8400-e29b-41d4-a716-446655440000/flow;sweep", error));
}

TEST_CASE("CalibrationCapabilityBase exposes the JSON hooks through the trampoline", "[PluginCalibration][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;

    py::module_ orca = import_orca_module();
    REQUIRE(py::hasattr(orca, "calibration"));
    py::object calibration = orca.attr("calibration");
    REQUIRE(py::hasattr(calibration, "CalibrationCapabilityBase"));

    py::dict globals;
    globals["orca"] = orca;
    py::exec(R"(
class Probe(orca.calibration.CalibrationCapabilityBase):
    def get_name(self):
        return "550e8400-e29b-41d4-a716-446655440000/flow_sweep"
    def get_label(self):
        return "Flow sweep"
    def get_defaults(self):
        return {"start": 0.9, "end": 1.1, "step": 0.01}
    def validate(self, parameters, context):
        return {"ok": parameters["end"] >= parameters["start"], "errors": [], "warnings": []}
    def prepare(self, parameters, context):
        return {"objects": [{"role": "specimen", "parameters": parameters}]}
    def get_ui(self):
        return "<html></html>"
_probe = Probe()
)", globals);

    py::object probe = globals["_probe"];
    auto       iface = probe.cast<std::shared_ptr<CalibrationPluginCapability>>();
    REQUIRE(iface);

    CHECK(iface->get_type() == PluginCapabilityType::Calibration);
    CHECK(iface->get_name() == "550e8400-e29b-41d4-a716-446655440000/flow_sweep");
    CHECK(iface->get_label() == "Flow sweep");
    CHECK(iface->get_defaults() == json{{"start", 0.9}, {"end", 1.1}, {"step", 0.01}});
    CHECK(iface->get_ui() == "<html></html>");

    const json parameters = json{{"start", 0.9}, {"end", 1.1}, {"step", 0.01}};
    const json context    = json{{"printer_preset", "Test printer"}};
    CHECK(iface->validate(parameters, context) == json{{"ok", true}, {"errors", json::array()}, {"warnings", json::array()}});
    CHECK(iface->prepare(parameters, context) ==
          json{{"objects", json::array({json{{"role", "specimen"}, {"parameters", parameters}}})}});
}

TEST_CASE("CalibrationCapabilityBase defaults get_ui to empty and requires the other hooks", "[PluginCalibration][Python]")
{
    ensure_python_initialized();
    py::gil_scoped_acquire gil;

    py::module_ orca = import_orca_module();

    py::dict globals;
    globals["orca"] = orca;
    py::exec(R"(
class Minimal(orca.calibration.CalibrationCapabilityBase):
    def get_name(self):
        return "550e8400-e29b-41d4-a716-446655440000/minimal"
    def get_label(self):
        return "Minimal"
    def get_defaults(self):
        return {}
    def validate(self, parameters, context):
        return {"ok": True}
    def prepare(self, parameters, context):
        return {}
_minimal = Minimal()

class Incomplete(orca.calibration.CalibrationCapabilityBase):
    def get_name(self):
        return "550e8400-e29b-41d4-a716-446655440000/incomplete"
    def get_label(self):
        return "Incomplete"
    def get_defaults(self):
        return {}
    def prepare(self, parameters, context):
        return {}
_incomplete = Incomplete()
)", globals);

    auto minimal = globals["_minimal"].cast<std::shared_ptr<CalibrationPluginCapability>>();
    REQUIRE(minimal);
    CHECK(minimal->get_ui().empty());
    CHECK(minimal->validate(json::object(), json::object()) == json{{"ok", true}});

    auto incomplete = globals["_incomplete"].cast<std::shared_ptr<CalibrationPluginCapability>>();
    REQUIRE(incomplete);
    CHECK_THROWS_AS(incomplete->validate(json::object(), json::object()), std::runtime_error);
}
