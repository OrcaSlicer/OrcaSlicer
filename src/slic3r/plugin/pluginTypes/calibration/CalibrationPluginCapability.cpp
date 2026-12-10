#include "CalibrationPluginCapability.hpp"

#include "CalibrationPluginCapabilityTrampoline.hpp"
#include "slic3r/plugin/PluginDescriptor.hpp"
#include "slic3r/plugin/PluginJsonPy.hpp"

#include <algorithm>
#include <boost/log/trivial.hpp>
#include <cctype>
#include <cstddef>
#include <memory>
#include <pybind11/pybind11.h>
#include <string>

namespace py = pybind11;

namespace Slic3r {

namespace {

constexpr std::size_t calibration_max_local_id_length = 256;

bool is_identity_separator_or_space(char ch)
{
    const auto value = static_cast<unsigned char>(ch);
    return ch == ';' || value <= 0x20 || value == 0x7f;
}

} // namespace

bool is_valid_calibration_capability_name(std::string_view name, std::string& error)
{
    error.clear();

    const std::size_t slash = name.find('/');
    if (slash == std::string_view::npos) {
        error = "Calibration capability get_name() must return \"<provider-uuid>/<local-id>\"";
        return false;
    }
    if (name.find('/', slash + 1) != std::string_view::npos) {
        error = "Calibration capability get_name() must contain exactly one '/'";
        return false;
    }

    const std::string provider(name.substr(0, slash));
    const bool        has_uppercase =
        std::any_of(provider.begin(), provider.end(), [](unsigned char ch) { return std::isupper(ch) != 0; });
    if (!is_uuid(provider) || has_uppercase) {
        error = "Calibration capability get_name() provider '" + provider +
                "' is not a canonical lowercase 8-4-4-4-12 UUID";
        return false;
    }

    const std::string_view local_id = name.substr(slash + 1);
    if (local_id.empty()) {
        error = "Calibration capability get_name() local id must not be empty";
        return false;
    }
    if (local_id.size() > calibration_max_local_id_length) {
        error = "Calibration capability get_name() local id is longer than " +
                std::to_string(calibration_max_local_id_length) + " bytes";
        return false;
    }
    for (char ch : local_id) {
        if (is_identity_separator_or_space(ch)) {
            error = "Calibration capability get_name() local id must not contain ';' or whitespace";
            return false;
        }
    }

    return true;
}

void CalibrationPluginCapability::RegisterBindings(py::module_& module)
{
    BOOST_LOG_TRIVIAL(debug) << "Registering orca.calibration bindings";

    auto calibration = module.def_submodule("calibration", "Calibration plugin API");

    py::class_<CalibrationPluginCapability, PluginCapabilityInterface, PyCalibrationPluginCapabilityTrampoline,
               std::shared_ptr<CalibrationPluginCapability>>(
        calibration, "CalibrationCapabilityBase",
        "Base for a calibration capability: one test contributed to the host's calibration workflow.\n"
        "The host owns discovery, the UI shell, project changes and the registry. This base exposes only\n"
        "stable identity, presentation text, JSON parameter defaults, validation and a declarative\n"
        "preparation result; it cannot mutate the project, presets, UI or registry.\n\n"
        "get_name() is required and must return \"<provider-uuid>/<local-id>\": provider-uuid is the\n"
        "plugin-owned canonical lowercase 8-4-4-4-12 UUID and local-id is the test's id within that provider.\n"
        "The host reads it once when the plugin loads, so it must not change.")
        .def(py::init<>())
        .def("get_type", &CalibrationPluginCapability::get_type, "Return PluginType.Calibration.")
        .def("get_label", &CalibrationPluginCapability::get_label,
             "Required. Return the display label for this calibration. It is presentation only and is\n"
             "never used to resolve or identify the test.")
        .def(
            "get_defaults",
            [](const CalibrationPluginCapability& self) { return ::Slic3r::json_to_py(self.get_defaults()); },
            "Required. Return the default parameter values as a JSON-compatible dict. The host shows these\n"
            "as the starting values and may use them when the user resets the test.")
        .def(
            "validate",
            [](const CalibrationPluginCapability& self, py::object parameters, py::object context) {
                return ::Slic3r::json_to_py(
                    self.validate(::Slic3r::py_to_json(parameters), ::Slic3r::py_to_json(context)));
            },
            py::arg("parameters"), py::arg("context"),
            "Required. Check parameters against the host-supplied read-only context. Both arguments are\n"
            "JSON-compatible values. Return a JSON-compatible result: {\"ok\": True, \"errors\": [],\n"
            "\"warnings\": []} for valid input, or {\"ok\": False, \"errors\": [\"...\"], \"warnings\": [...]}\n"
            "otherwise. The host reports errors and does not silently clamp or reinterpret values.")
        .def(
            "prepare",
            [](const CalibrationPluginCapability& self, py::object parameters, py::object context) {
                return ::Slic3r::json_to_py(
                    self.prepare(::Slic3r::py_to_json(parameters), ::Slic3r::py_to_json(context)));
            },
            py::arg("parameters"), py::arg("context"),
            "Required. Return a JSON-compatible declarative plan for the host to validate and apply. It\n"
             "must not change the project, presets or UI; applying the plan and\n"
            "the unsaved-change prompt remain host work. This interface does not apply the plan.")
        .def("get_ui", &CalibrationPluginCapability::get_ui,
             "Reserved for a future HTML UI. The host currently presents a JSON parameter editor.");
}

} // namespace Slic3r
