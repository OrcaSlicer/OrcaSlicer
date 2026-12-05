#include "ProfileLibrary.hpp"

#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "Config.hpp"
#include "Preset.hpp"
#include "PresetBundle.hpp"
#include "PrintConfig.hpp"
#include "Semver.hpp"

namespace Slic3r {
namespace {

std::string string_option(const DynamicPrintConfig &config, const char *key)
{
    const auto *opt = config.option<ConfigOptionString>(key);
    return opt == nullptr ? std::string() : opt->value;
}

// The product a filament_id stands for is named by the preset's alias, or else by its name
// without the "@..." variant suffix, which is how scripts/orca_profile_tool.py names it.
std::string product_name(const Preset &preset)
{
    if (!preset.alias.empty())
        return preset.alias;
    std::string name = preset.name.substr(0, preset.name.find('@'));
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    return name;
}

// An Orca Filament Library product that names no printer, by list or by condition, fits every
// printer except where a vendor's own preset shadows it (Preset::m_excluded_from). Those
// exceptions show in the per-printer lists, so this set only saves repeating the common case.
bool fits_every_printer(const Preset &preset)
{
    if (preset.vendor == nullptr || preset.vendor->name != PresetBundle::ORCA_FILAMENT_LIBRARY)
        return false;
    const auto *printers = preset.config.option<ConfigOptionStrings>("compatible_printers");
    return (printers == nullptr || printers->values.empty()) &&
           string_option(preset.config, "compatible_printers_condition").empty();
}

const VendorProfile::PrinterModel *find_model(const Preset &printer, const std::string &model_name)
{
    if (printer.vendor == nullptr)
        return nullptr;
    for (const VendorProfile::PrinterModel &model : printer.vendor->models)
        if (model.name == model_name)
            return &model;
    return nullptr;
}

bool contains(const std::vector<std::string> &values, const std::string &value)
{
    return std::find(values.begin(), values.end(), value) != values.end();
}

} // namespace

nlohmann::json collect_profile_library(PresetBundle &bundle)
{
    nlohmann::json bundles = nlohmann::json::object();
    for (const auto &[id, vendor] : bundle.vendors)
        bundles[id] = vendor.config_version.to_string();

    nlohmann::json        filaments = nlohmann::json::object();
    std::set<std::string> universal;
    for (const Preset &preset : bundle.filaments) {
        if (!preset.is_system || preset.filament_id.empty())
            continue;
        // Where two presets give one id different identities, the first loaded wins, as in the app.
        if (!filaments.contains(preset.filament_id))
            filaments[preset.filament_id] = {{"vendor", preset.config.get_filament_vendor()},
                                             {"name", product_name(preset)},
                                             {"type", preset.config.get_filament_type()}};
        if (fits_every_printer(preset))
            universal.insert(preset.filament_id);
    }

    struct UsedModel
    {
        const VendorProfile::PrinterModel *profile;
        std::string                        vendor;
        std::vector<std::string>           nozzles; // in the order their printer presets load
    };
    std::map<std::string, UsedModel> used_models;
    nlohmann::json                   printers = nlohmann::json::array();
    for (const Preset &printer : bundle.printers) {
        if (!printer.is_system)
            continue;
        const std::string model  = string_option(printer.config, "printer_model");
        const std::string nozzle = string_option(printer.config, "printer_variant");
        if (model.empty() || nozzle.empty())
            continue;

        std::set<std::string> ids;
        for (const Preset *filament : bundle.get_filament_presets_for_printer(printer, false))
            if (!filament->filament_id.empty())
                ids.insert(filament->filament_id);
        printers.push_back({{"preset", printer.name}, {"model", model}, {"nozzle", nozzle}, {"filaments", ids}});

        auto [it, inserted] = used_models.try_emplace(
            model, UsedModel{find_model(printer, model), printer.vendor ? printer.vendor->name : std::string(), {}});
        if (!contains(it->second.nozzles, nozzle))
            it->second.nozzles.push_back(nozzle);
    }

    // A model lists only the nozzles some printer preset has, so every listed nozzle has an answer.
    // They follow the model's own order where the vendor profile gives one.
    nlohmann::json models = nlohmann::json::object();
    for (const auto &[name, used] : used_models) {
        std::vector<std::string> nozzles;
        if (used.profile != nullptr)
            for (const VendorProfile::PrinterVariant &variant : used.profile->variants)
                if (contains(used.nozzles, variant.name) && !contains(nozzles, variant.name))
                    nozzles.push_back(variant.name);
        for (const std::string &nozzle : used.nozzles)
            if (!contains(nozzles, nozzle))
                nozzles.push_back(nozzle);
        models[name] = {{"vendor", used.vendor},
                        {"model_id", used.profile != nullptr ? used.profile->model_id : std::string()},
                        {"nozzles", nozzles}};
    }

    return {{"bundles", bundles},
            {"filaments", filaments},
            {"universal_filaments", universal},
            {"models", models},
            {"printers", printers}};
}

} // namespace Slic3r
