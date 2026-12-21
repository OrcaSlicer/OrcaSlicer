#pragma once

#include <cstddef>
#include <string>
#include <unordered_map>
#include <vector>

namespace Slic3r {

class DynamicPrintConfig;
struct FilamentVariantUse;

// Orca: the pressure advance and volumetric speed limits of a filament by nozzle diameter. filament_nozzle_variant lists
// a filament's nozzle diameters, shared by its extruder variants, and these settings hold one value per extruder variant
// and nozzle diameter, variant first, or one value per variant for every nozzle. The default list, a single 0, keeps one
// value per variant.
// See docs/HLSD/filament-values-by-nozzle.md.

// The settings with a value per nozzle diameter.
const std::vector<std::string>& filament_nozzle_value_keys();
bool is_filament_nozzle_value_key(const std::string& key);
// Those settings with the diameters and the extruder variants their values are laid out by.
const std::vector<std::string>& filament_nozzle_layout_keys();

// The diameters of one filament's config, sorted; empty while its values apply to every nozzle.
std::vector<double> nozzle_variant_diameters(const DynamicPrintConfig& filament_config);
// The values each extruder variant holds per setting: the diameters' count, or 1 without diameters.
size_t nozzle_variant_count(const DynamicPrintConfig& filament_config);

// The value at a nozzle diameter of one variant's values at the diameters: PCHIP through them, the nearest value
// outside them. Without diameters, or with one value, the first value applies to every nozzle. With zero_is_off a nozzle
// whose nearest value is 0 gets 0, and the values of the others are interpolated without the zeros.
double nozzle_value_at(const std::vector<double>& diameters, const std::vector<double>& values, double nozzle_diameter, bool zero_is_off = false);
// Writes each variant's single value of a setting at every diameter, so the setting holds one value per variant and
// diameter. A setting of another width is left as it is.
void expand_nozzle_values(DynamicPrintConfig& filament_config, const std::string& setting, size_t variant_count);
// The value of a number setting of one filament's config for an extruder variant at a nozzle diameter.
double nozzle_value(const DynamicPrintConfig& filament_config, const std::string& setting, size_t variant, double nozzle_diameter);
// Sets a number setting of one filament's config for every variant and diameter, as a calibration print forces it.
void set_nozzle_values(DynamicPrintConfig& filament_config, const std::string& setting, double value);

// A child preset that writes these settings without its own diameters writes them for its parent's, so it
// takes the parent's list before its values are sized.
void inherit_nozzle_variant(DynamicPrintConfig& child_config, const DynamicPrintConfig& parent_config);

// Editing one filament's config. Adding or removing a diameter keeps the values at the other diameters. The first
// diameter also adds first_diameters, which keep the value each variant had; removing the last one leaves that
// diameter's values for every nozzle.
void add_nozzle_variant(DynamicPrintConfig& filament_config, double nozzle_diameter, const std::vector<double>& first_diameters);
void remove_nozzle_variant(DynamicPrintConfig& filament_config, double nozzle_diameter);
// Reads one filament's values again at other diameters (at 0.4 mm without any), so another config's values can be
// compared or merged with them index by index.
void relayout_nozzle_values(DynamicPrintConfig& filament_config, const std::vector<double>& diameters);
// The reference to compare a filament's config with, such as its parent's: with its values read at the config's
// diameters, in storage, when it lists other ones. Only the values that really differ then show as different.
const DynamicPrintConfig& fit_nozzle_values(const DynamicPrintConfig& reference, const DynamicPrintConfig& filament_config, DynamicPrintConfig& storage);
// Sets the values that options lists ("setting#index" of source) in another filament's config, each at its own nozzle
// diameter, which the config lists too from then on. A value the source has for every nozzle is set at each diameter.
void transfer_nozzle_values(DynamicPrintConfig& filament_config, const DynamicPrintConfig& source, const std::vector<std::string>& options);

// In a config of one or more filaments (each filament's variants after the other's, as filament_self_index numbers
// them), replaces each variant's values of these settings with its value at entry_diameters[variant], and the
// diameter lists with 0. The config then holds one value per variant, as the variant code reads it. Returns false
// when the diameter lists do not match the filaments, leaving the config unchanged, or when a setting's values do
// not add up to them, leaving that setting's values.
bool collapse_nozzle_values(DynamicPrintConfig& config, const std::vector<double>& entry_diameters);
// The nozzle diameter each variant of a config of filaments prints with: the one chosen for the filament in
// filament_diameter_map, else that of the extruder of the filament's use of that variant in uses, or else of the
// filament in filament_map (1-based). nozzle_diameter holds one per extruder.
std::vector<double> variant_nozzle_diameters(const DynamicPrintConfig& config, const std::vector<double>& nozzle_diameter,
                                             const std::vector<int>& filament_map,
                                             const std::unordered_map<int, std::vector<FilamentVariantUse>>* uses = nullptr);
// collapse_nozzle_values() for a full print config, at the diameters of its own nozzle_diameter and filament_map.
bool collapse_print_nozzle_values(DynamicPrintConfig& full_config, const std::unordered_map<int, std::vector<FilamentVariantUse>>* uses = nullptr);

// The extruder variants, diameters and values of these settings of each filament of a full print config, and the reverse, which
// gives the filaments of a collapsed config their values per diameter back. A filament with an empty config keeps its
// collapsed values, and so does a setting without a value per variant and diameter, at every diameter.
std::vector<DynamicPrintConfig> split_nozzle_values(const DynamicPrintConfig& full_config, size_t filament_count);
void join_nozzle_values(DynamicPrintConfig& full_config, const std::vector<DynamicPrintConfig>& filaments);

} // namespace Slic3r
