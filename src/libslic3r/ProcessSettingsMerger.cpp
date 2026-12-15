#include "ProcessSettingsMerger.hpp"

#include "Config.hpp"
#include "Preset.hpp"
#include "PrintConfig.hpp"

#include <algorithm>
#include <cstddef>
#include <iterator>
#include <set>
#include <string>
#include <utility>

namespace Slic3r {

namespace {

using OptionKeys = ProcessSettingsMerger::OptionKeys;

bool same_option(const DynamicPrintConfig &source, const DynamicPrintConfig &target, const std::string &key)
{
    const ConfigOption *left = source.option(key);
    const ConfigOption *right = target.option(key);
    return left == right || (left && right && *left == *right);
}

OptionKeys transferable_differences(const DynamicPrintConfig &source, const DynamicPrintConfig &reference, bool no_transfer_variant,
                                    bool *omitted_nozzle_options = nullptr)
{
    const bool skip_variants = no_transfer_variant ||
        !same_option(source, reference, "print_extruder_variant") || !same_option(source, reference, "print_extruder_id");
    OptionKeys keys = deep_diff(source, reference);
    keys.erase(std::remove_if(keys.begin(), keys.end(), [&](const std::string &key) {
        const auto hash = key.find('#');
        const std::string name = key.substr(0, hash);
        if (is_profile_metadata(name) || name == "print_extruder_variant" || name == "print_extruder_id")
            return true;
        if (!source.has(name) || !reference.has(name))
            return true;
        if (hash == std::string::npos)
            return false;
        // A transfer can replace an existing entry, but must never add a nozzle to the target.
        const auto *target_vector = dynamic_cast<const ConfigOptionVectorBase *>(reference.option(name));
        const bool missing_entry = target_vector == nullptr || std::stoul(key.substr(hash + 1)) >= target_vector->size();
        if ((skip_variants || missing_entry) && print_options_with_variant.count(name) != 0) {
            if (omitted_nozzle_options)
                *omitted_nozzle_options = true;
            return true;
        }
        return missing_entry;
    }), keys.end());
    return ProcessSettingsMerger::normalize_keys(std::move(keys));
}

// Validate only the selected entry of a vector. Other nozzles may have different values.
void remove_invalid_values(OptionKeys &keys, const DynamicPrintConfig &source, OptionKeys *rejected = nullptr)
{
    keys.erase(std::remove_if(keys.begin(), keys.end(), [&](const std::string &key) {
        const auto hash = key.find('#');
        const std::string name = key.substr(0, hash);
        const auto *def = print_config_def.get(name);
        const auto *opt = source.option(name);
        if (!def || !opt)
            return false;
        auto valid_vector = [&](const auto &values, const auto &numeric_value) {
            if (hash == std::string::npos)
                return std::all_of(values.begin(), values.end(), [&](auto v) { return def->is_value_valid(numeric_value(v)); });
            const size_t index = std::stoul(key.substr(hash + 1));
            return index < values.size() && def->is_value_valid(numeric_value(values[index]));
        };
        const auto number = [](double value) { return value; };
        bool valid = true;
        switch (opt->type()) {
        case coInt: valid = def->is_value_valid(opt->getInt()); break;
        case coFloat: case coPercent: case coFloatOrPercent: valid = def->is_value_valid(opt->getFloat()); break;
        case coInts: valid = valid_vector(static_cast<const ConfigOptionVector<int> *>(opt)->values, number); break;
        case coFloats: case coPercents: valid = valid_vector(static_cast<const ConfigOptionVector<double> *>(opt)->values, number); break;
        case coFloatsOrPercents:
            valid = valid_vector(static_cast<const ConfigOptionVector<FloatOrPercent> *>(opt)->values,
                                 [](const FloatOrPercent &value) { return value.value; });
            break;
        default: break;
        }
        if (!valid && rejected)
            rejected->push_back(key);
        return !valid;
    }), keys.end());
}

OptionKeys intersection(const OptionKeys &left, const OptionKeys &right)
{
    OptionKeys result;
    std::set_intersection(left.begin(), left.end(), right.begin(), right.end(), std::back_inserter(result));
    return result;
}

} // namespace

ProcessSettingsMerger::OptionKeys ProcessSettingsMerger::TransferSelection::all_options() const
{
    OptionKeys keys = system_default_options;
    keys.insert(keys.end(), unsaved_options.begin(), unsaved_options.end());
    return normalize_keys(std::move(keys));
}

ProcessSettingsMerger::OptionKeys ProcessSettingsMerger::normalize_keys(OptionKeys keys)
{
    std::sort(keys.begin(), keys.end());
    keys.erase(std::unique(keys.begin(), keys.end()), keys.end());
    return keys;
}

DynamicPrintConfig ProcessSettingsMerger::merge_settings(
    const DynamicPrintConfig &saved_settings,
    const DynamicPrintConfig &edited_settings,
    const DynamicPrintConfig &target_settings,
    const TransferSelection &selection,
    bool no_transfer_variant)
{
    DynamicPrintConfig merged = target_settings;
    auto apply = [&](const DynamicPrintConfig &source, const OptionKeys &selected) {
        if (selected.empty())
            return;
        auto keys = intersection(normalize_keys(selected), transferable_differences(source, merged, no_transfer_variant));
        remove_invalid_values(keys, source);
        merged.apply_only(source, keys);
    };
    apply(saved_settings, selection.system_default_options);
    apply(edited_settings, selection.unsaved_options);
    return merged;
}

ProcessSettingsMerger::TransferableSettings ProcessSettingsMerger::transferable_settings(
    const DynamicPrintConfig &saved_settings,
    const DynamicPrintConfig &edited_settings,
    const DynamicPrintConfig *parent_settings,
    const DynamicPrintConfig *target_settings,
    bool no_transfer_variant,
    bool include_saved)
{
    TransferableSettings settings;
    settings.unsaved_options = transferable_differences(edited_settings, saved_settings, no_transfer_variant, &settings.omitted_nozzle_options);

    const DynamicPrintConfig *reference = target_settings ? target_settings : parent_settings;
    if (include_saved && reference) {
        const OptionKeys saved = transferable_differences(saved_settings, *reference, no_transfer_variant, &settings.omitted_nozzle_options);
        std::set_difference(saved.begin(), saved.end(), settings.unsaved_options.begin(), settings.unsaved_options.end(),
                            std::back_inserter(settings.system_default_options));
    }
    if (target_settings)
        settings.unsaved_options = intersection(settings.unsaved_options, transferable_differences(edited_settings, *target_settings, no_transfer_variant,
                                                                                                   include_saved ? &settings.omitted_nozzle_options : nullptr));
    remove_invalid_values(settings.unsaved_options, edited_settings, &settings.invalid_options);
    remove_invalid_values(settings.system_default_options, saved_settings, &settings.invalid_options);
    return settings;
}

ProcessSettingsMerger::TransferSourceSettings ProcessSettingsMerger::transfer_source_settings(
    const DynamicPrintConfig &saved_settings,
    const DynamicPrintConfig &edited_settings,
    const DynamicPrintConfig *parent_settings)
{
    TransferSourceSettings source;
    source.saved_settings = saved_settings;
    source.edited_settings = edited_settings;
    source.has_parent_config = parent_settings != nullptr;
    if (parent_settings != nullptr)
        source.parent_config = *parent_settings;
    return source;
}

ProcessSettingsMerger::TransferSelection ProcessSettingsMerger::default_selection(const TransferableSettings &settings)
{
    TransferSelection selection;
    selection.unsaved_options = settings.unsaved_options;
    return selection;
}

} // namespace Slic3r
