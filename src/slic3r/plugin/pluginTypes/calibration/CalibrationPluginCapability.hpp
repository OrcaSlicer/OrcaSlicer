#pragma once

#include "slic3r/plugin/PythonPluginInterface.hpp"

#include <nlohmann/json.hpp>
#include <pybind11/pybind11.h>

#include <string>
#include <string_view>

namespace Slic3r {

// A calibration capability's get_name() is the stable identity stored in recipes and used to
// resolve the exact provider and test. It is "<provider-uuid>/<local-id>": a canonical lowercase
// 8-4-4-4-12 UUID owned by the plugin, followed by one non-empty local id. The local id cannot
// contain '/', ';' or whitespace. Returns false and fills error for a malformed identity.
bool is_valid_calibration_capability_name(std::string_view name, std::string& error);

// Base for a calibration capability: a host-visible test contributed by a plugin. The host owns
// discovery, the UI shell, project changes and the registry; this interface only supplies the
// stable identity, presentation text, JSON parameter defaults, validation and a declarative
// preparation result. It deliberately offers no way to mutate the project or presets.
class CalibrationPluginCapability : public PluginCapabilityInterface
{
public:
    PluginCapabilityType get_type() const override { return PluginCapabilityType::Calibration; }

    // Required from Python. get_name() is inherited and must return the stable
    // "<provider-uuid>/<local-id>" identity checked by is_valid_calibration_capability_name().
    virtual std::string    get_label() const = 0;
    virtual nlohmann::json get_defaults() const = 0;
    virtual nlohmann::json validate(const nlohmann::json& parameters, const nlohmann::json& context) const = 0;
    virtual nlohmann::json prepare(const nlohmann::json& parameters, const nlohmann::json& context) const  = 0;

    // Optional. An empty result means the host presents the parameters without a plugin-provided UI.
    virtual std::string get_ui() const { return {}; }

    static void RegisterBindings(pybind11::module_& module);
};

} // namespace Slic3r
