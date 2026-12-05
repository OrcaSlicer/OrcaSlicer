#pragma once

// In-memory plates for ProjectProcessSettings tests, with the print presets
// installed on this "computer". No GUI, preset bundle or files.
#include "libslic3r/Config.hpp"
#include "libslic3r/PlatePrintSetup.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ProjectProcessSettings.hpp"

#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace Test {

struct ProcessPlates final : ProcessSettingsPlates
{
    std::vector<PlatePrintSetup> setups;
    std::vector<DynamicPrintConfig> options;
    std::vector<std::string> stages;
    std::map<std::string, DynamicPrintConfig> presets;
    std::set<int> invalidated;

    // A plate holding `config`, which also names its print preset.
    int add(const DynamicPrintConfig& config, const std::string& stage = {}, const DynamicPrintConfig& plate_options = {})
    {
        PlatePrintSetup setup;
        setup.config = config;
        setups.push_back(std::move(setup));
        options.push_back(plate_options);
        stages.push_back(stage);
        return int(setups.size()) - 1;
    }

    int plate_count() const override { return int(setups.size()); }
    PlatePrintSetup& plate_setup(int plate) override { return setups.at(plate); }
    const PlatePrintSetup& plate_setup(int plate) const override { return setups.at(plate); }
    DynamicPrintConfig& plate_options(int plate) override { return options.at(plate); }
    const DynamicPrintConfig& plate_options(int plate) const override { return options.at(plate); }
    const std::string& plate_stage(int plate) const override { return stages.at(plate); }
    const DynamicPrintConfig* process_preset(const std::string& name) const override
    {
        const auto found = presets.find(name);
        return found == presets.end() ? nullptr : &found->second;
    }
    void invalidate_plate(int plate) override { invalidated.insert(plate); }
};

// A complete print config whose print preset `name` is installed with the same values.
inline DynamicPrintConfig install_preset(ProcessPlates& plates, const std::string& name,
                                         const DynamicPrintConfig& values = {})
{
    auto config = DynamicPrintConfig::full_print_config();
    config.apply(values);
    config.set_key_value("print_settings_id", new ConfigOptionString(name));
    plates.presets[name] = config;
    return config;
}

// Any applied edit stores every plate's cascade. Clearing absent project
// settings changes nothing else.
inline bool store_cascades(ProjectProcessSettings& process)
{
    return process.catalog().project.empty() &&
        process.apply(process.prepare(ProcessSettingsTarget::Project, 0, {}, nullptr));
}

}} // namespace Slic3r::Test
