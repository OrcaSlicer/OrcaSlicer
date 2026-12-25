#include "U1Config.hpp"

#include "libslic3r/AppConfig.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <set>
#include <stdexcept>
#include <utility>

namespace SlicerPerfTest {
namespace {
namespace fs = std::filesystem;
using namespace Slic3r;

constexpr const char* U1_MODEL  = "Snapmaker U1";
constexpr const char* U1_PRESET = "Snapmaker U1 (0.4 nozzle)";

class PresetDirectories
{
public:
    PresetDirectories() : m_resources(resources_dir()), m_data(data_dir()), m_temporary(temporary_dir()) {}
    ~PresetDirectories()
    {
        set_resources_dir(m_resources);
        set_data_dir(m_data);
        set_temporary_dir(m_temporary);
    }

private:
    std::string m_resources;
    std::string m_data;
    std::string m_temporary;
};

std::string string_option(const DynamicPrintConfig& config, const char* key)
{
    const auto* value = config.option<ConfigOptionString>(key);
    return value ? value->value : std::string();
}

bool valid_resources(const fs::path& path)
{
    return fs::is_regular_file(path / "profiles" / "Snapmaker.json") && fs::is_directory(path / "profiles" / "Snapmaker") &&
           fs::is_regular_file(path / "profiles" / "OrcaFilamentLibrary.json");
}

void copy_vendor(const fs::path& resources, const fs::path& system, const std::string& vendor)
{
    fs::copy_file(resources / "profiles" / (vendor + ".json"), system / (vendor + ".json"));
    const fs::path source = resources / "profiles" / vendor;
    for (const auto& entry : fs::recursive_directory_iterator(source)) {
        if (!entry.is_regular_file() || entry.path().extension() != ".json")
            continue;
        const fs::path target = system / vendor / entry.path().lexically_relative(source);
        fs::create_directories(target.parent_path());
        fs::copy_file(entry.path(), target);
    }
}

std::size_t filament_count(const DynamicPrintConfig& config)
{
    const auto* ids = config.option<ConfigOptionStrings>("filament_settings_id");
    if (ids && !ids->values.empty())
        return ids->values.size();
    // Plain 3MFs have no preset identities. Infer only the metadata's logical
    // filament count; never add IDs or change the project's filament settings.
    const auto* diameters = config.option<ConfigOptionFloats>("filament_diameter");
    if (diameters && !diameters->values.empty())
        return diameters->values.size();
    return FullPrintConfig::defaults().filament_diameter.values.size();
}

void replace_printer_tail(DynamicPrintConfig& config, const std::string& key, const std::string& tail)
{
    const auto*       existing = config.option<ConfigOptionStrings>(key);
    const std::size_t size     = filament_count(config) + 2;
    // An empty vector is the native representation of absent bundle metadata.
    if (existing && !existing->values.empty() && existing->values.size() != size)
        throw std::runtime_error("Unexpected process/filament/printer metadata shape: " + key);
    if ((!existing || existing->values.empty()) && tail.empty())
        return;
    std::vector<std::string> values = existing ? existing->values : std::vector<std::string>();
    if (values.empty())
        values.resize(size);
    values.back() = tail;
    config.set_key_value(key, new ConfigOptionStrings(std::move(values)));
}

std::vector<std::string> printer_keys()
{
    std::vector<std::string> keys;
    for (const auto& key : Preset::printer_options())
        if (key != "inherits")
            keys.push_back(key);
    if (std::find(keys.begin(), keys.end(), "printer_settings_id") == keys.end())
        keys.emplace_back("printer_settings_id");
    return keys;
}

void overlay_machine(DynamicPrintConfig& config, const DynamicPrintConfig& machine, const std::string& inherits)
{
    const auto keys = printer_keys();
    for (const auto& key : keys) {
        const ConfigOption* option = machine.option(key);
        if (!option)
            throw std::runtime_error("Normalized U1 printer preset lacks option: " + key);
        config.set_key_value(key, option->clone());
    }
    // Full project configs store inheritance per domain, not the preset's plain inherits.
    replace_printer_tail(config, "inherits_group", inherits);
    replace_printer_tail(config, "different_settings_to_system", "");
}

void require_u1(const DynamicPrintConfig& config)
{
    const auto* nozzles = config.option<ConfigOptionFloats>("nozzle_diameter");
    if (string_option(config, "printer_model") != U1_MODEL || string_option(config, "printer_variant") != "0.4" || !nozzles ||
        nozzles->values.size() != 4 ||
        !std::all_of(nozzles->values.begin(), nozzles->values.end(), [](double diameter) { return diameter == 0.4; }))
        throw std::runtime_error("Native preset is not Snapmaker U1 with four 0.4 mm nozzles");
}

std::string printer_tail(const DynamicPrintConfig& config)
{
    const auto* group = config.option<ConfigOptionStrings>("inherits_group");
    if (!group || group->values.empty())
        return {};
    if (group->values.size() != filament_count(config) + 2)
        throw std::runtime_error("Converted project has inconsistent inherits_group");
    return group->values.back();
}

} // namespace

fs::path resolve_resources(const fs::path& requested, const fs::path& executable)
{
    if (!requested.empty()) {
        if (!valid_resources(requested))
            throw std::runtime_error("--resources must contain the native Snapmaker and OrcaFilamentLibrary profiles");
        return fs::absolute(requested).lexically_normal();
    }
    const fs::path        directory  = fs::absolute(executable).parent_path();
    std::vector<fs::path> candidates = {directory / "resources", directory / ".." / "resources", directory / ".." / "Resources",
                                        directory / ".." / "share" / "Snapmaker_Orca", directory / ".." / "share" / "OrcaSlicer"};
#ifdef SLIC3R_RESOURCES_DIR
    candidates.emplace_back(fs::u8path(SLIC3R_RESOURCES_DIR));
#endif
    for (const auto& candidate : candidates)
        if (valid_resources(candidate))
            return fs::absolute(candidate).lexically_normal();
    throw std::runtime_error("Native U1 presets were not found; pass --resources DIR");
}

U1Conversion apply_u1_printer(DynamicPrintConfig& config, const fs::path& resources, const fs::path& owned_workspace)
{
    U1Conversion result;
    result.source_printer = string_option(config, "printer_model");
    result.target_preset  = string_option(config, "printer_settings_id");
    if (result.source_printer == U1_MODEL)
        return result;
    if (!valid_resources(resources))
        throw std::runtime_error("Cannot convert project: native U1 resource profiles are missing");

    fs::create_directories(owned_workspace);
    const fs::path isolated = owned_workspace / "u1_presets";
    if (!fs::create_directory(isolated))
        throw std::runtime_error("U1 preset workspace must be fresh: " + isolated.u8string());
    const fs::path system = isolated / "system";
    fs::create_directories(system);
    copy_vendor(resources, system, "OrcaFilamentLibrary");
    copy_vendor(resources, system, "Snapmaker");
    fs::create_directories(isolated / "temporary");

    PresetDirectories restore_directories;
    set_resources_dir(resources.u8string());
    set_data_dir(isolated.u8string());
    set_temporary_dir((isolated / "temporary").u8string());
    AppConfig app;
    app.set_variant("Snapmaker", U1_MODEL, "0.4", true);
    PresetBundle bundle;
    bundle.setup_directories();
    PresetBundle::PresetPreferences preferred;
    preferred.printer_model_id = U1_MODEL;
    preferred.printer_variant  = "0.4";
    bundle.load_presets(app, ForwardCompatibilitySubstitutionRule::EnableSilent, preferred);
    if (!bundle.printers.find_preset(U1_PRESET, false))
        throw std::runtime_error("Exact native Snapmaker U1 0.4 preset was not loaded");
    bundle.printers.select_preset_by_name(U1_PRESET, true);
    const Preset& preset = bundle.printers.get_selected_preset();
    if (preset.name != U1_PRESET)
        throw std::runtime_error("Exact native U1 preset selection failed");
    require_u1(preset.config);

    DynamicPrintConfig machine = preset.config;
    machine.set_key_value("printer_settings_id", new ConfigOptionString(preset.name));
    DynamicPrintConfig converted = config;
    overlay_machine(converted, machine, preset.inherits());
    require_u1(converted);
    std::set<std::string> all_keys;
    for (const auto& key : config.keys())
        all_keys.insert(key);
    for (const auto& key : converted.keys())
        all_keys.insert(key);
    for (const auto& key : all_keys) {
        const ConfigOption* before = config.option(key);
        const ConfigOption* after  = converted.option(key);
        if (!before || !after || !(*before == *after))
            result.changed_keys.push_back(key);
    }
    config               = std::move(converted);
    result.converted     = true;
    result.target_preset = preset.name;
    return result;
}

void apply_u1_printer_options(DynamicPrintConfig& config, const DynamicPrintConfig& converted_project)
{
    require_u1(converted_project);
    DynamicPrintConfig converted = config;
    overlay_machine(converted, converted_project, printer_tail(converted_project));
    require_u1(converted);
    config = std::move(converted);
}

} // namespace SlicerPerfTest
