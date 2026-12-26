#include "FilamentNozzleValues.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include <boost/algorithm/string/split.hpp>
#include <boost/log/trivial.hpp>

#include "Config.hpp"
#include "PrintConfig.hpp"
#include "GCode/PchipInterpolatorHelper.hpp"

namespace Slic3r {

namespace {

constexpr const char* nozzle_variant_key = "filament_nozzle_variant";
constexpr const char* value_count_key    = "filament_dev_value_count";
// Diameters closer than this are the same nozzle.
constexpr double      diameter_epsilon   = 1e-6;

bool same_diameter(double a, double b) { return std::abs(a - b) < diameter_epsilon; }

// A list with a non-positive diameter has none: the default single 0, or a joined config's 0 per filament.
std::vector<double> list_diameters(std::vector<double> list)
{
    if (std::any_of(list.begin(), list.end(), [](double diameter) { return diameter <= 0.; }))
        list.clear();
    return list;
}

void insert_diameter(std::vector<double>& diameters, double diameter)
{
    if (std::none_of(diameters.begin(), diameters.end(), [diameter](double d) { return same_diameter(d, diameter); }))
        diameters.insert(std::upper_bound(diameters.begin(), diameters.end(), diameter), diameter);
}

size_t nearest_diameter(const std::vector<double>& diameters, double nozzle_diameter)
{
    size_t nearest = 0;
    for (size_t i = 1; i < diameters.size(); ++i)
        if (std::abs(diameters[i] - nozzle_diameter) < std::abs(diameters[nearest] - nozzle_diameter) - diameter_epsilon)
            nearest = i;
    return nearest;
}

// A 0 turns a speed limit and the bridge pressure advance off, while a pressure advance of 0 is a value as any other.
bool zero_turns_off(const std::string& setting) { return setting != "pressure_advance"; }

ConfigOptionVectorBase* setting_values(DynamicPrintConfig& config, const std::string& setting)
{
    return static_cast<ConfigOptionVectorBase*>(config.option(setting));
}

const ConfigOptionVectorBase* setting_values(const DynamicPrintConfig& config, const std::string& setting)
{
    return static_cast<const ConfigOptionVectorBase*>(config.option(setting));
}

// The values each variant of one filament's config holds of a setting: one per diameter, or one for every nozzle.
size_t values_per_variant(const DynamicPrintConfig& config, const ConfigOptionVectorBase& values, size_t diameter_count)
{
    const auto* variants = config.option<ConfigOptionStrings>("filament_extruder_variant");
    return values.size() == (variants != nullptr && !variants->empty() ? variants->size() : 1) ? 1 : diameter_count;
}

void append_value(ConfigOptionVectorBase& to, const ConfigOptionVectorBase& from, size_t index)
{
    const size_t end = to.size();
    to.resize(end + 1, &from);
    to.set_at(&from, end, index);
}

// Appends a variant's value at a nozzle diameter, from its count values starting at offset. Numbers are interpolated,
// and any other value is the one of the nearest diameter.
void append_value_at(ConfigOptionVectorBase& to, const std::string& setting, const std::vector<double>& diameters,
                     const ConfigOptionVectorBase& from, size_t offset, size_t count, double nozzle_diameter)
{
    const auto* numbers = dynamic_cast<const ConfigOptionFloats*>(&from);
    if (count == 1 || numbers == nullptr) {
        append_value(to, from, count == 1 ? offset : offset + nearest_diameter(diameters, nozzle_diameter));
        return;
    }
    std::vector<double> values;
    for (size_t i = 0; i < count; ++i)
        values.push_back(numbers->get_at(offset + i));
    static_cast<ConfigOptionFloats&>(to).values.push_back(nozzle_value_at(diameters, values, nozzle_diameter, zero_turns_off(setting)));
}

// Rewrites one filament's values from its diameters to new_diameters, each value as the variant gives it there.
// Without new diameters each variant keeps its value at single_diameter.
void rewrite_diameters(DynamicPrintConfig& config, const std::vector<double>& new_diameters, double single_diameter)
{
    const std::vector<double> diameters = nozzle_variant_diameters(config);
    const std::vector<double> targets   = new_diameters.empty() ? std::vector<double>{single_diameter} : new_diameters;
    for (const std::string& key : filament_nozzle_value_keys()) {
        ConfigOptionVectorBase* opt = setting_values(config, key);
        if (opt == nullptr || opt->empty())
            continue;
        const ConfigOptionUniquePtr old(opt->clone());
        const auto&                 old_values = static_cast<const ConfigOptionVectorBase&>(*old);
        const size_t                count      = values_per_variant(config, old_values, std::max<size_t>(1, diameters.size()));
        opt->clear();
        for (size_t variant = 0; variant < std::max<size_t>(1, old_values.size() / count); ++variant)
            for (double diameter : targets)
                append_value_at(*opt, key, diameters, old_values, variant * count, count, diameter);
    }
    config.option<ConfigOptionFloats>(nozzle_variant_key, true)->values = new_diameters.empty() ? std::vector<double>{0.} : new_diameters;
}

// The counts of a joined config's diameter lists, one per filament, as the project records them.
std::vector<size_t> recorded_counts(const DynamicPrintConfig& config)
{
    std::vector<size_t> counts;
    const auto*         recorded = config.option<ConfigOptionStrings>(value_count_key);
    if (recorded == nullptr)
        return counts;
    const std::string prefix = std::string(nozzle_variant_key) + ':';
    for (const std::string& entry : recorded->values)
        if (entry.compare(0, prefix.size(), prefix) == 0) {
            std::vector<std::string> items;
            boost::algorithm::split(items, entry.substr(prefix.size()), [](char c) { return c == ','; });
            for (const std::string& item : items)
                counts.push_back(size_t(std::max(0, std::atoi(item.c_str()))));
            break;
        }
    return counts;
}

// Each filament's diameters in a config of filament_count filaments.
bool filament_diameter_lists(const DynamicPrintConfig& config, size_t filament_count, std::vector<std::vector<double>>& lists)
{
    lists.assign(filament_count, {});
    const auto* opt = config.option<ConfigOptionFloats>(nozzle_variant_key);
    if (opt == nullptr || opt->empty())
        return true;
    const std::vector<double>& values = opt->values;
    if (values.size() == 1) {
        // A config built from the defaults: every filament shares the one list.
        lists.assign(filament_count, list_diameters(values));
        return true;
    }
    std::vector<size_t> counts = filament_count == 1 ? std::vector<size_t>{values.size()} : recorded_counts(config);
    if (counts.empty() && values.size() == filament_count)
        counts.assign(filament_count, 1);
    size_t total = 0;
    for (size_t count : counts)
        total += count;
    if (counts.size() != filament_count || total != values.size())
        return false;
    size_t offset = 0;
    for (size_t filament = 0; filament < filament_count; ++filament) {
        lists[filament] = list_diameters(std::vector<double>(values.begin() + offset, values.begin() + offset + counts[filament]));
        offset += counts[filament];
    }
    return true;
}

// The filament (1-based) each variant of a config of one or more filaments belongs to.
std::vector<int> variant_owners(const DynamicPrintConfig& config)
{
    const auto*      variants = config.option<ConfigOptionStrings>("filament_extruder_variant");
    std::vector<int> owners(variants != nullptr && !variants->empty() ? variants->size() : 1, 1);
    if (const auto* self_index = config.option<ConfigOptionInts>("filament_self_index"); self_index != nullptr && self_index->size() == owners.size())
        for (size_t entry = 0; entry < owners.size(); ++entry)
            owners[entry] = std::max(self_index->values[entry], 1);
    return owners;
}

} // namespace

const std::vector<std::string>& filament_nozzle_value_keys()
{
    static const std::vector<std::string> keys{"pressure_advance",
                                               "adaptive_pressure_advance",
                                               "adaptive_pressure_advance_model",
                                               "adaptive_pressure_advance_overhangs",
                                               "adaptive_pressure_advance_bridges",
                                               "filament_max_volumetric_speed",
                                               "filament_max_external_volumetric_speed"};
    return keys;
}

bool is_filament_nozzle_value_key(const std::string& key)
{
    const std::vector<std::string>& keys = filament_nozzle_value_keys();
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

const std::vector<std::string>& filament_nozzle_layout_keys()
{
    static const std::vector<std::string> keys = [] {
        std::vector<std::string> layout{nozzle_variant_key, "filament_extruder_variant"};
        layout.insert(layout.end(), filament_nozzle_value_keys().begin(), filament_nozzle_value_keys().end());
        return layout;
    }();
    return keys;
}

std::vector<double> nozzle_variant_diameters(const DynamicPrintConfig& filament_config)
{
    const auto* opt = filament_config.option<ConfigOptionFloats>(nozzle_variant_key);
    return opt == nullptr ? std::vector<double>() : list_diameters(opt->values);
}

size_t nozzle_variant_count(const DynamicPrintConfig& filament_config)
{
    return std::max<size_t>(1, nozzle_variant_diameters(filament_config).size());
}

double nozzle_value_at(const std::vector<double>& diameters, const std::vector<double>& values, double nozzle_diameter, bool zero_is_off)
{
    if (values.empty())
        return 0.;
    if (values.size() == 1 || diameters.size() != values.size())
        return values.front();
    const size_t nearest = nearest_diameter(diameters, nozzle_diameter);
    if (same_diameter(diameters[nearest], nozzle_diameter) || (zero_is_off && values[nearest] == 0.))
        return values[nearest];
    std::vector<double> point_diameters, point_values;
    for (size_t i = 0; i < values.size(); ++i)
        if (!zero_is_off || values[i] != 0.) {
            point_diameters.push_back(diameters[i]);
            point_values.push_back(values[i]);
        }
    return point_values.size() == 1 ? point_values.front() : PchipInterpolatorHelper(point_diameters, point_values).interpolate(nozzle_diameter);
}

void expand_nozzle_values(DynamicPrintConfig& filament_config, const std::string& setting, size_t variant_count)
{
    const size_t            count = nozzle_variant_count(filament_config);
    ConfigOptionVectorBase* opt   = setting_values(filament_config, setting);
    if (opt == nullptr || count == 1 || opt->size() != variant_count)
        return;
    const ConfigOptionUniquePtr per_variant(opt->clone());
    opt->clear();
    for (size_t i = 0; i < variant_count * count; ++i)
        append_value(*opt, static_cast<const ConfigOptionVectorBase&>(*per_variant), i / count);
}

double nozzle_value(const DynamicPrintConfig& filament_config, const std::string& setting, size_t variant, double nozzle_diameter)
{
    const auto* opt = filament_config.option<ConfigOptionFloats>(setting);
    if (opt == nullptr || opt->empty())
        return 0.;
    const std::vector<double> diameters = nozzle_variant_diameters(filament_config);
    const size_t              count     = values_per_variant(filament_config, *opt, std::max<size_t>(1, diameters.size()));
    ConfigOptionFloats        value;
    append_value_at(value, setting, diameters, *opt, variant * count, count, nozzle_diameter);
    return value.values.front();
}

void inherit_nozzle_variant(DynamicPrintConfig& child_config, const DynamicPrintConfig& parent_config)
{
    if (!child_config.has(nozzle_variant_key) && !nozzle_variant_diameters(parent_config).empty())
        child_config.set_key_value(nozzle_variant_key, parent_config.option(nozzle_variant_key)->clone());
}

void set_nozzle_values(DynamicPrintConfig& filament_config, const std::string& setting, double value)
{
    if (auto* opt = filament_config.option<ConfigOptionFloats>(setting))
        std::fill(opt->values.begin(), opt->values.end(), value);
}

void add_nozzle_variant(DynamicPrintConfig& filament_config, double nozzle_diameter, const std::vector<double>& first_diameters)
{
    std::vector<double> diameters = nozzle_variant_diameters(filament_config);
    if (diameters.empty())
        for (double diameter : first_diameters)
            if (diameter > 0.)
                insert_diameter(diameters, diameter);
    insert_diameter(diameters, nozzle_diameter);
    rewrite_diameters(filament_config, diameters, nozzle_diameter);
}

void remove_nozzle_variant(DynamicPrintConfig& filament_config, double nozzle_diameter)
{
    std::vector<double> diameters = nozzle_variant_diameters(filament_config);
    diameters.erase(std::remove_if(diameters.begin(), diameters.end(), [nozzle_diameter](double d) { return same_diameter(d, nozzle_diameter); }),
                    diameters.end());
    rewrite_diameters(filament_config, diameters, nozzle_diameter);
}

void relayout_nozzle_values(DynamicPrintConfig& filament_config, const std::vector<double>& diameters)
{
    if (nozzle_variant_diameters(filament_config) != diameters)
        rewrite_diameters(filament_config, diameters, 0.4);
}

const DynamicPrintConfig& fit_nozzle_values(const DynamicPrintConfig& reference, const DynamicPrintConfig& filament_config, DynamicPrintConfig& storage)
{
    const ConfigOption*       list      = reference.option(nozzle_variant_key);
    const std::vector<double> diameters = nozzle_variant_diameters(filament_config);
    if (list == nullptr || nozzle_variant_diameters(reference) == diameters)
        return reference;
    storage = reference;
    relayout_nozzle_values(storage, diameters);
    // The list itself still compares as it is.
    storage.set_key_value(nozzle_variant_key, list->clone());
    return storage;
}

void transfer_nozzle_values(DynamicPrintConfig& filament_config, const DynamicPrintConfig& source, const std::vector<std::string>& options)
{
    const std::vector<double> source_diameters = nozzle_variant_diameters(source);
    std::vector<double>       diameters        = nozzle_variant_diameters(filament_config);
    for (double diameter : source_diameters)
        insert_diameter(diameters, diameter);
    const size_t count = std::max<size_t>(1, diameters.size()), source_count = std::max<size_t>(1, source_diameters.size());
    for (const std::string& option : options) {
        const size_t                  hash   = option.find('#');
        const std::string             key    = option.substr(0, hash);
        const ConfigOptionVectorBase* values = setting_values(source, key);
        ConfigOptionVectorBase*       target = setting_values(filament_config, key);
        if (!is_filament_nozzle_value_key(key) || hash == std::string::npos || values == nullptr || target == nullptr)
            continue;
        relayout_nozzle_values(filament_config, diameters);
        const size_t index = size_t(std::atoi(option.c_str() + hash + 1)), first = index / source_count * count;
        for (size_t i = 0; i < count && first + i < target->size(); ++i)
            if (source_diameters.empty() || same_diameter(diameters[i], source_diameters[index % source_count]))
                target->set_at(values, first + i, index);
    }
}

bool collapse_nozzle_values(DynamicPrintConfig& config, const std::vector<double>& entry_diameters)
{
    const size_t entries = entry_diameters.size();
    if (entries == 0 || config.option<ConfigOptionFloats>(nozzle_variant_key) == nullptr)
        return true;
    std::vector<int> owners(entries, 1);
    if (const auto* self_index = config.option<ConfigOptionInts>("filament_self_index"); self_index != nullptr && self_index->size() == entries)
        owners = self_index->values;
    for (int& owner : owners)
        owner = std::max(owner, 1);
    const int filament_count = *std::max_element(owners.begin(), owners.end());

    std::vector<std::vector<double>> lists;
    if (!filament_diameter_lists(config, size_t(filament_count), lists)) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": the nozzle diameter lists do not match the filaments";
        return false;
    }
    auto count_of = [&lists](int owner) { return std::max<size_t>(1, lists[size_t(owner - 1)].size()); };
    size_t expected = 0;
    for (int owner : owners)
        expected += count_of(owner);
    if (expected == entries)
        return true; // one value per variant already

    bool collapsed = true;
    for (const std::string& key : filament_nozzle_value_keys()) {
        ConfigOptionVectorBase* opt = setting_values(config, key);
        if (opt == nullptr || opt->size() == entries)
            continue;
        if (opt->size() != expected) {
            // A value written for every variant and nozzle, as a calibration print forces it, reads the same at every index.
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": " << key << " holds " << opt->size() << " values instead of " << expected;
            collapsed = false;
            continue;
        }
        const ConfigOptionUniquePtr per_diameter(opt->clone());
        size_t                      offset = 0;
        opt->clear();
        for (size_t entry = 0; entry < entries; ++entry) {
            const size_t count = count_of(owners[entry]);
            append_value_at(*opt, key, lists[size_t(owners[entry] - 1)], static_cast<const ConfigOptionVectorBase&>(*per_diameter), offset, count,
                            entry_diameters[entry]);
            offset += count;
        }
    }
    config.option<ConfigOptionFloats>(nozzle_variant_key)->values.assign(size_t(filament_count), 0.);
    if (auto* recorded = config.option<ConfigOptionStrings>(value_count_key)) {
        const std::string prefix = std::string(nozzle_variant_key) + ':';
        recorded->values.erase(std::remove_if(recorded->values.begin(), recorded->values.end(),
                                              [&prefix](const std::string& entry) { return entry.compare(0, prefix.size(), prefix) == 0; }),
                               recorded->values.end());
        if (recorded->values.empty())
            config.erase(value_count_key);
    }
    return collapsed;
}

std::vector<double> variant_nozzle_diameters(const DynamicPrintConfig& config, const std::vector<double>& nozzle_diameter,
                                             const std::vector<int>& filament_map,
                                             const std::unordered_map<int, std::vector<FilamentVariantUse>>* uses)
{
    const auto*  variants   = config.option<ConfigOptionStrings>("filament_extruder_variant");
    const auto*  self_index = config.option<ConfigOptionInts>("filament_self_index");
    const auto*  chosen     = config.option<ConfigOptionStrings>("filament_diameter_map");
    const size_t entries    = variants != nullptr && !variants->empty() ? variants->size() : 1;
    auto diameter_of = [&nozzle_diameter](int extruder) {
        if (nozzle_diameter.empty())
            return 0.;
        return nozzle_diameter[size_t(std::clamp(extruder, 0, int(nozzle_diameter.size()) - 1))];
    };
    std::vector<double> diameters;
    for (size_t entry = 0; entry < entries; ++entry) {
        const int filament = self_index != nullptr && entry < self_index->size() ? self_index->values[entry] - 1 : 0;
        // A diameter chosen for the filament wins, as for its line widths (nozzle_diameter_for_filament()).
        if (const double diameter = chosen == nullptr || filament < 0 ? 0. : chosen_nozzle_diameter(chosen->values, size_t(filament)); diameter > 0.) {
            diameters.push_back(diameter);
            continue;
        }
        int       extruder = filament >= 0 && size_t(filament) < filament_map.size() ? filament_map[size_t(filament)] - 1 : 0;
        if (uses != nullptr && variants != nullptr && entry < variants->size())
            if (auto it = uses->find(filament); it != uses->end())
                for (const FilamentVariantUse& use : it->second)
                    if (get_extruder_variant_string(use.extruder_type, use.nozzle_volume_type) == variants->values[entry]) {
                        extruder = use.extruder_id;
                        break;
                    }
        diameters.push_back(diameter_of(extruder));
    }
    return diameters;
}

std::vector<DynamicPrintConfig> split_nozzle_values(const DynamicPrintConfig& full_config, size_t filament_count)
{
    std::vector<DynamicPrintConfig> filaments(filament_count);
    const auto*                     variants      = full_config.option<ConfigOptionStrings>("filament_extruder_variant");
    const std::vector<int>          owners        = variant_owners(full_config);
    const size_t                    project_count = size_t(*std::max_element(owners.begin(), owners.end()));
    std::vector<std::vector<double>> lists;
    if (!filament_diameter_lists(full_config, project_count, lists))
        return filaments;
    for (size_t filament = 0; filament < std::min(filament_count, project_count); ++filament) {
        const std::vector<double>& diameters = lists[filament];
        filaments[filament].set_key_value(nozzle_variant_key, new ConfigOptionFloats(diameters.empty() ? std::vector<double>{0.} : diameters));
        std::vector<std::string> filament_variants;
        for (size_t entry = 0; variants != nullptr && entry < variants->size(); ++entry)
            if (owners[entry] == int(filament) + 1)
                filament_variants.push_back(variants->values[entry]);
        if (!filament_variants.empty())
            filaments[filament].set_key_value("filament_extruder_variant", new ConfigOptionStrings(filament_variants));
    }
    for (const std::string& key : filament_nozzle_value_keys()) {
        const ConfigOptionVectorBase* opt = setting_values(full_config, key);
        // The filament (0-based) each value belongs to.
        std::vector<size_t> value_owners;
        for (int owner : owners)
            value_owners.insert(value_owners.end(), std::max<size_t>(1, lists[size_t(owner - 1)].size()), size_t(owner - 1));
        if (opt == nullptr || opt->size() != value_owners.size())
            continue;
        for (size_t filament = 0; filament < std::min(filament_count, project_count); ++filament) {
            auto* values = static_cast<ConfigOptionVectorBase*>(opt->clone());
            values->clear();
            for (size_t i = 0; i < value_owners.size(); ++i)
                if (value_owners[i] == filament)
                    append_value(*values, *opt, i);
            filaments[filament].set_key_value(key, values);
        }
    }
    return filaments;
}

void join_nozzle_values(DynamicPrintConfig& full_config, const std::vector<DynamicPrintConfig>& filaments)
{
    if (std::all_of(filaments.begin(), filaments.end(), [](const DynamicPrintConfig& filament) { return filament.empty(); }))
        return;
    const std::vector<int> owners = variant_owners(full_config);
    for (const std::string& key : filament_nozzle_value_keys()) {
        ConfigOptionVectorBase* opt = setting_values(full_config, key);
        if (opt == nullptr || opt->empty())
            continue;
        const ConfigOptionUniquePtr collapsed(opt->clone());
        opt->clear();
        for (size_t filament = 0; filament < filaments.size(); ++filament) {
            const size_t count    = nozzle_variant_count(filaments[filament]);
            const size_t variants = size_t(std::count(owners.begin(), owners.end(), int(filament) + 1));
            if (const ConfigOptionVectorBase* own = setting_values(filaments[filament], key); own != nullptr && !own->empty() && own->size() == variants * count) {
                opt->append(own);
                continue;
            }
            for (size_t entry = 0; entry < owners.size(); ++entry)
                if (owners[entry] == int(filament) + 1)
                    for (size_t i = 0; i < count; ++i)
                        append_value(*opt, static_cast<const ConfigOptionVectorBase&>(*collapsed), entry);
        }
    }
    std::vector<const DynamicPrintConfig*> lists;
    for (const DynamicPrintConfig& filament : filaments)
        lists.push_back(&filament);
    set_filament_dev_options(full_config, lists);
}

bool collapse_print_nozzle_values(DynamicPrintConfig& full_config, const std::unordered_map<int, std::vector<FilamentVariantUse>>* uses)
{
    const auto* nozzle_diameter = full_config.option<ConfigOptionFloats>("nozzle_diameter");
    const auto* filament_map    = full_config.option<ConfigOptionInts>("filament_map");
    return collapse_nozzle_values(full_config, variant_nozzle_diameters(full_config, nozzle_diameter ? nozzle_diameter->values : std::vector<double>(),
                                                                        filament_map ? filament_map->values : std::vector<int>(), uses));
}

} // namespace Slic3r
