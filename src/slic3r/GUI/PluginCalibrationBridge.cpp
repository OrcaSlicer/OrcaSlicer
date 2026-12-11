#include "PluginCalibrationBridge.hpp"

#include "GUI_App.hpp"
#include "I18N.hpp"
#include "Plater.hpp"
#include "PluginCalibrationPlan.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "slic3r/plugin/PluginManager.hpp"
#include "slic3r/plugin/pluginTypes/calibration/CalibrationPluginCapability.hpp"

#include <nlohmann/json.hpp>
#include <boost/log/trivial.hpp>

#include <exception>
#include <memory>
#include <string_view>
#include <utility>

namespace Slic3r { namespace GUI {
namespace {

using Capability = CalibrationPluginCapability;
constexpr size_t max_parameters_bytes = 1024 * 1024;

std::shared_ptr<Capability> find_plugin_calibration(const std::string& provider, const std::string& id)
{
    constexpr std::string_view prefix = "plugin:";
    if (provider.compare(0, prefix.size(), prefix) != 0)
        return {};
    const std::string name = provider.substr(prefix.size()) + "/" + id;
    auto cap = PluginManager::instance().get_plugin_capability(name, PluginCapabilityType::Calibration);
    return std::dynamic_pointer_cast<Capability>(cap);
}

// The read-only context a capability validates and prepares against: the presets the calibration
// would print with. It is also the token that detects a preset change while the plugin runs.
nlohmann::json plugin_calibration_context(const PresetBundle& bundle)
{
    return {{"printer_preset", bundle.printers.get_edited_preset().name},
            {"process_preset", bundle.prints.get_edited_preset().name},
            {"filament_preset", bundle.filament_presets.empty() ? std::string() : bundle.filament_presets.front()}};
}

} // namespace

bool plugin_calibration_available(const std::string& provider, const std::string& id)
{
    return static_cast<bool>(find_plugin_calibration(provider, id));
}

std::vector<PluginCalibrationEntry> list_plugin_calibrations()
{
    std::vector<PluginCalibrationEntry> entries;
    for (const auto& base : PluginManager::instance().get_plugin_capabilities("", PluginCapabilityType::Calibration)) {
        auto capability = std::dynamic_pointer_cast<Capability>(base);
        if (!capability || !capability->is_enabled())
            continue;
        const auto separator = capability->name().find('/');
        if (separator == std::string::npos)
            continue;
        try {
            PluginCapabilityInterface::RefCounter guard(*capability);
            const nlohmann::json defaults = capability->get_defaults();
            if (!defaults.is_object())
                continue;
            std::string text = defaults.dump(2);
            if (text.size() > max_parameters_bytes)
                continue;
            entries.push_back({"plugin:" + capability->name().substr(0, separator),
                               capability->name().substr(separator + 1), capability->get_label(), std::move(text)});
        } catch (const std::exception&) {
            // A failing provider must not prevent other calibrations from being listed.
        }
    }
    return entries;
}

bool prepare_plugin_calibration(Plater& plater, const std::string& provider, const std::string& id,
                                const nlohmann::json& parameters, Ops::Prompts prompts, std::string& error, bool* cancelled)
{
    error.clear();
    if (cancelled != nullptr)
        *cancelled = false;
    auto capability = find_plugin_calibration(provider, id);
    PresetBundle* bundle = wxGetApp().preset_bundle;
    if (!capability || !bundle) {
        error = _u8L("The calibration plugin or printer presets are unavailable.");
        return false;
    }
    if (plater.printer_technology() != ptFFF) {
        error = _u8L("Plugin calibrations require a filament printer.");
        return false;
    }
    if (wxGetApp().has_current_preset_changes()) {
        error = _u8L("Save or discard modified presets before preparing a plugin calibration.");
        return false;
    }
    try {
        if (!parameters.is_object() || parameters.dump().size() > max_parameters_bytes) {
            error = _u8L("Calibration parameters must be a JSON object no larger than 1 MiB.");
            return false;
        }
        const Preset* slot = bundle->filament_presets.empty() ? nullptr :
            bundle->filaments.find_preset(bundle->filament_presets.front());
        if (bundle->printers.get_selected_preset().is_project_embedded ||
            bundle->prints.get_selected_preset().is_project_embedded || (slot && slot->is_project_embedded)) {
            error = _u8L("Select saved presets before preparing a plugin calibration.");
            return false;
        }
        PluginCapabilityInterface::RefCounter guard(*capability);
        const uint64_t revision = plater.project_revision();
        const nlohmann::json context = plugin_calibration_context(*bundle);
        const nlohmann::json validation = capability->validate(parameters, context);
        if (!validation.is_object() || !validation.value("ok", false)) {
            error = _u8L("The plugin rejected the calibration parameters.");
            if (validation.is_object() && validation.contains("errors") && validation["errors"].is_array() &&
                !validation["errors"].empty() && validation["errors"][0].is_string())
                error = validation["errors"][0].get<std::string>();
            return false;
        }
        const auto parsed = validate_plugin_calibration_plan(capability->prepare(parameters, context));
        if (!parsed.ok()) {
            BOOST_LOG_TRIVIAL(warning) << "Invalid plugin calibration plan: " << parsed.error;
            error = _u8L("The plugin returned an invalid calibration plan. See the log for details.");
            return false;
        }
        if (!capability->is_enabled() || find_plugin_calibration(provider, id) != capability ||
            plater.project_revision() != revision || plugin_calibration_context(*bundle) != context) {
            error = _u8L("The plugin or project changed while preparing the calibration.");
            return false;
        }
        const Plater::CalibrationOutcome outcome = plater.calib_plugin_plan(parsed.plan, prompts);
        if (outcome == Plater::CalibrationOutcome::Prepared)
            return true;
        if (cancelled != nullptr)
            *cancelled = outcome == Plater::CalibrationOutcome::Cancelled;
        error = outcome == Plater::CalibrationOutcome::Cancelled ? _u8L("Calibration cancelled.") :
            _u8L("The calibration could not be prepared. The project may have changed.");
    } catch (const std::exception& ex) {
        BOOST_LOG_TRIVIAL(error) << "Calibration plugin failed: " << ex.what();
        error = _u8L("The calibration plugin failed. See the log for details.");
    }
    return false;
}

void show_plugin_calibrations(wxWindow* parent, Plater& plater)
{
    const auto entries = list_plugin_calibrations();
    show_plugin_calibration_dialog(parent, entries, [&plater](const PluginCalibrationEntry& entry,
                                                             const std::string& text, std::string& error) {
        const nlohmann::json parameters = nlohmann::json::parse(text, nullptr, false);
        if (parameters.is_discarded()) {
            error = _u8L("Invalid JSON parameters.");
            return false;
        }
        bool cancelled = false;
        const bool prepared =
            prepare_plugin_calibration(plater, entry.provider, entry.id, parameters, Ops::Prompts::Ask, error, &cancelled);
        return prepared || cancelled;
    });
}

}} // namespace Slic3r::GUI
