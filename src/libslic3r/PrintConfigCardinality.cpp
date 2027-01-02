#include "PrintConfigCardinality.hpp"

#include "Config.hpp"
#include "PrintConfig.hpp"
#include "Preset.hpp"

#include <algorithm>
#include <cassert>
#include <cstddef>
#include <map>
#include <set>
#include <string>
#include <tuple>
#include <vector>

namespace Slic3r {

// ===================== Classification: the key sets and the map they build =====================

// One key set per cardinality. The *_extra and custom_keys sets below are cardinality's own, spelled out one key per
// line so they are the discoverable place to see - and change - a classification. The variant / GUI /
// preset sets are owned by other subsystems and are referenced (not copied) in build_cardinality_map, so they
// cannot drift; see the comments there.

// Per-extruder to cardinality but absent from the GUI per-extruder set (printer_extruder_options).
static const std::set<std::string> per_extruder_extra_keys = {
    "extruder_offset",
    "extruder_colour",
};

// Per-filament to cardinality but not filament-preset fields, so absent from Preset::filament_options().
static const std::set<std::string> per_filament_extra_keys = {
    "filament_map",             // raw indexed read @ ToolOrdering.cpp
    "filament_colour",          // deliberately commented out of filament_options()
    "filament_colour_type",
    "filament_multi_colour",
    "filament_nozzle_map",
    "filament_volume_map",
    "filament_diameter_map",
    // Mixed-colour slot metadata: one entry per slot, kept in step by PresetBundle's slot sizing.
    "filament_is_mixed",
    "filament_mixed_components",
    "filament_mixed_sublayer_ratios",
    "filament_mixed_gradient",
    "filament_mixed_gradient_range",
    "filament_mixed_gradient_curve",
    "filament_mixed_gradient_per_part",
};

// Per-extruder options that a hotend rack printer (H3C) may author with one value per rack slot instead: the
// extruders back to back, each taking extruder_max_nozzle_count slots. get_default_nozzle_volume_slots() reads
// both shapes. They stay PerExtruder, so any other length is still sized per extruder, but a list that already has
// one value per rack slot is kept whole (see is_rack_slot_length).
static const std::set<std::string> per_rack_slot_keys = {
    "default_nozzle_volume_type",
};

// Vector options the sizer must NOT resize (matrices, geometry, bookkeeping). Listed explicitly so
// build_cardinality_map classifies every vector option: a new vector option that is neither per-N nor here
// trips the [Cardinality] completeness test rather than silently going unsized. This is also the audit surface
// - the LATENT group at the end are per-N in disguise, candidates to promote to a real cardinality.
static const std::set<std::string> custom_keys = {
    // Build-area geometry and point lists (owner-sized).
    "bed_exclude_area",
    "printable_area",
    "parallel_printheads_bed_exclude_areas",
    "wrapping_exclude_area",
    "head_wrap_detect_zone",
    "start_end_points",
    "grab_length",

    // Physical rack slots and mappings are maintained by nozzle synchronization and grouping.
    "ams_nozzle_idx",
    "default_extruder_nozzle_stats",
    "extruder_nozzle_diameter",
    "extruder_nozzle_slot",
    "extruder_nozzle_status",

    // Layer profiles keep optional overrides by physical tool, including inactive slots.
    "extruder_layer_height",
    "range_extruder_layer_height",

    // Flush / wiping volumes (matrices and multipliers, not one-per-N).
    "flush_volumes_matrix",
    "flush_volumes_vector",
    "flush_multiplier",
    "wiping_volumes_extruders",

    // Compatibility and preset / profile bookkeeping.
    "compatible_prints",
    "compatible_printers",
    "compatible_machine_expression_group",
    "compatible_process_expression_group",
    "inherits_group",
    "different_settings_to_system",
    "print_compatible_printers",
    "upward_compatible_machine",
    "preset_names",
    "filament_settings_id",
    "default_filament_profile",
    "filament_ids",
    "extruder_ams_count",
    "filament_dev_value_count",

    // Print-sequence, SLA corrections, post-process, and other owner-sized vectors.
    "first_layer_print_sequence",
    "other_layers_print_sequence",
    "material_correction",
    "relative_correction",
    "post_process",
    "wipe_tower_x",
    "wipe_tower_y",
    "small_area_infill_flow_compensation_model",

    // Plugin name/capability lists (print and printer options, not one-per-N).
    "plugins",
    "slicing_pipeline_plugin",
    "printer_plugins",
    "printer_asset_plugins",

    // IDEX/IQEX parallel-print modes: one entry per user-defined mode, not per extruder.
    "imex_mode_names",
    "imex_mode_active_tools",
    "imex_mode_gcodes",

    // --- LATENT per-N: currently Custom to preserve behavior, but each is really per-N. Promote in a follow-up. ---
    "extruder_variant_list",        // per-extruder
    "physical_extruder_map",        // per-extruder
    "nozzle_volume_type",           // per-extruder
    "extruder_nozzle_count",        // per-extruder
    "extruder_nozzle_volume_type",  // per-extruder
    "extruder_nozzle_stats",        // per-extruder
    "deretract_speed_extruder_change", // per-extruder (printer field, not in printer_extruder_options)
    "filament_self_index",          // per-filament
    "filament_map_2",               // per-filament (sibling of filament_map)
    "filament_max_temperature_drop_when_ec", // per-filament
    "flush_multiplier_fast",        // flush multiplier, not one-per-N (sibling of flush_multiplier)
    "machine_min_extruding_rate",   // sibling of the PerExtruderVariantDual machine_max_*
    "machine_min_travel_rate",      // sibling of the PerExtruderVariantDual machine_max_*
};

// The "plain" per-filament options: vector-typed filament_options() that are neither variant-expanded nor
// Custom. A pure function of static schema, so it is cached on first use.
static const std::set<std::string> &plain_per_filament_options()
{
    static const std::set<std::string> keys = [] {
        std::set<std::string> k;
        for (const std::string &key : Preset::filament_options()) {
            if (filament_options_with_variant.count(key) || custom_keys.count(key) || filament_dev_options.count(key))
                continue;
            const ConfigOptionDef *def = print_config_def.get(key);
            if (def && def->default_value && def->default_value->is_vector())
                k.insert(key);
        }
        return k;
    }();
    return keys;
}

static std::map<std::string, ConfigCardinality> build_cardinality_map()
{
    std::map<std::string, ConfigCardinality> m;
    // A key may appear in several sets but must resolve to one cardinality (a conflict asserts), so order is irrelevant.
    auto classify_all = [&m](const std::set<std::string> &keys, ConfigCardinality a) {
        for (const std::string &k : keys) {
            const auto [it, inserted] = m.emplace(k, a);
            assert(inserted || it->second == a);
        }
    };

    // One classify_all per cardinality. "borrowed" sets are the subsystem's own (referenced, so they can't drift);
    // the *_extra / custom_keys sets are cardinality's own.
    classify_all(printer_extruder_options,       ConfigCardinality::PerExtruder);            // borrowed: GUI per-extruder
    classify_all(per_extruder_extra_keys,        ConfigCardinality::PerExtruder);            // cardinality-owned
    classify_all(printer_options_with_variant_1, ConfigCardinality::PerExtruderVariant);     // borrowed: variant expansion
    classify_all(printer_options_with_variant_2, ConfigCardinality::PerExtruderVariantDual); // borrowed: variant expansion
    classify_all(plain_per_filament_options(),   ConfigCardinality::PerFilament);            // borrowed: filament schema
    classify_all(per_filament_extra_keys,        ConfigCardinality::PerFilament);            // cardinality-owned
    classify_all(filament_options_with_variant,  ConfigCardinality::PerFilamentVariant);     // borrowed: variant expansion
    classify_all(print_options_with_variant,     ConfigCardinality::PerProcessVariant);      // borrowed: variant expansion
    classify_all(custom_keys,                    ConfigCardinality::Custom);                 // cardinality-owned
    classify_all(filament_dev_options,           ConfigCardinality::Custom);                 // borrowed: dev/AMS drying, excluded from filament sizing upstream
    return m;
}

ConfigCardinality cardinality_of(const std::string &opt_key)
{
    // Built on first use, so the sizing sets and print_config_def are already constructed.
    static const std::map<std::string, ConfigCardinality> m = build_cardinality_map();
    auto it = m.find(opt_key);
    return it == m.end() ? ConfigCardinality::Scalar : it->second;
}

// ===================== Counts and expected lengths =====================

// Returns `fallback` (not 0) for an empty or absent option: expected_size reads 0 as "not per-N", so a 0
// here would make enforce_cardinality skip it.
static size_t vector_size_or(const ConfigBase &config, const std::string &key, size_t fallback)
{
    const ConfigOption *o = config.option(key);
    if (o == nullptr || !o->is_vector())
        return fallback;
    const auto *vec = static_cast<const ConfigOptionVectorBase *>(o);
    return vec->empty() ? fallback : vec->size();
}

// Each extruder's extruder_max_nozzle_count, at least 1, summed. Equals the extruder count on a printer without a
// hotend rack.
static size_t rack_slot_count(const ConfigBase &config, size_t extruders)
{
    const auto *max_counts = dynamic_cast<const ConfigOptionIntsNullable *>(config.option("extruder_max_nozzle_count"));
    size_t      total      = 0;
    for (size_t eid = 0; eid < extruders; ++eid) {
        const bool unset = max_counts == nullptr || eid >= max_counts->values.size() || max_counts->is_nil(eid);
        total += unset ? 1 : size_t(std::max(1, max_counts->values[eid]));
    }
    return total;
}

// The counts as the config states them, with no floor applied.
static AxisCounts raw_axis_counts(const ConfigBase &config)
{
    AxisCounts n;
    n.extruders        = vector_size_or(config, "nozzle_diameter",           n.extruders);
    n.filaments        = vector_size_or(config, "filament_diameter",         n.filaments);
    n.extruder_variant = vector_size_or(config, "printer_extruder_variant",  n.extruder_variant);
    n.filament_variant = vector_size_or(config, "filament_extruder_variant", n.filament_variant);
    n.process_variant  = vector_size_or(config, "print_extruder_variant",    n.process_variant);
    n.rack_slots       = rack_slot_count(config, n.extruders);
    return n;
}

AxisCounts axis_counts(const ConfigBase &config)
{
    AxisCounts n = raw_axis_counts(config);
    // A variant list normally holds at least one slot per extruder/filament (more with multiple variants per
    // slot), so take its size but never below the base count: an absent or stale (default size-1) list must
    // not shrink per-variant options below the extruder/filament count. On the normal path the max() is a no-op.
    n.extruder_variant = std::max(n.extruder_variant, n.extruders);
    n.filament_variant = std::max(n.filament_variant, n.filaments);
    n.process_variant  = std::max(n.process_variant,  n.extruders);
    return n;
}

bool is_rack_slot_length(const std::string &opt_key, size_t size, const AxisCounts &n)
{
    return n.rack_slots > n.extruders && size == n.rack_slots && per_rack_slot_keys.count(opt_key) != 0;
}

size_t cardinality_stride(ConfigCardinality cardinality)
{
    return cardinality == ConfigCardinality::PerExtruderVariantDual ? 2 : 1;
}

size_t expected_size(ConfigCardinality cardinality, const AxisCounts &n)
{
    switch (cardinality) {
    case ConfigCardinality::PerExtruder:            return n.extruders;
    case ConfigCardinality::PerFilament:            return n.filaments;
    case ConfigCardinality::PerExtruderVariant:     return n.extruder_variant;
    case ConfigCardinality::PerExtruderVariantDual: return n.extruder_variant * cardinality_stride(cardinality);
    case ConfigCardinality::PerFilamentVariant:     return n.filament_variant;
    case ConfigCardinality::PerProcessVariant:      return n.process_variant;
    case ConfigCardinality::Scalar:
    case ConfigCardinality::Custom:                 return 0; // not per-N: the sizer leaves it alone
    }
    return 0;
}

// Per-N options a config authors to a length that contradicts its axis count (see the header). An option still
// at its schema default was not authored, so coercion may legitimately broadcast it - only a set wrong length counts.
std::vector<CardinalityMismatch> cardinality_contradictions(const ConfigBase &config)
{
    std::vector<CardinalityMismatch> bad;
    const AxisCounts n = axis_counts(config);
    for (const std::string &key : config.keys()) {
        const size_t want = expected_size(cardinality_of(key), n);
        if (want == 0)                                    // Scalar / Custom: not per-N
            continue;
        const ConfigOption *opt = config.option(key);
        if (opt == nullptr || !opt->is_vector())
            continue;
        const size_t got = static_cast<const ConfigOptionVectorBase *>(opt)->size();
        if (got == want || is_rack_slot_length(key, got, n))
            continue;
        const ConfigOptionDef *def = print_config_def.get(key);
        if (def != nullptr && def->default_value && *opt == *def->default_value)
            continue;
        bad.push_back({ key, got, want });
    }
    return bad;
}

// ===================== Applying cardinality: resize helpers =====================

// Resize to exactly `want`. An unset (empty) option with no default to replicate is left alone - "unset"
// is distinct from "wrong length".
static void resize_option(ConfigOption *opt, size_t want, const std::string &key)
{
    if (opt == nullptr || !opt->is_vector())
        return;
    auto *vec = static_cast<ConfigOptionVectorBase *>(opt);
    if (vec->size() == want)
        return;
    // Project-only keys (filament_colour_type, the mixed arrays) are not FullPrintConfig members; their
    // schema default is the fallback.
    const ConfigOption *def = FullPrintConfig::defaults().option(key);
    if (def == nullptr)
        if (const ConfigOptionDef *schema = print_config_def.get(key); schema != nullptr)
            def = schema->default_value.get();
    if (vec->empty()) {
        const bool default_empty = def == nullptr || !def->is_vector()
            || static_cast<const ConfigOptionVectorBase *>(def)->empty();
        if (default_empty)
            return; // some options (e.g. extruder_printable_area) have an empty default
    }
    // A new filament has no explicit nozzle choice. Don't copy the first filament's diameter.
    if (key == "filament_diameter_map" && opt->type() == coStrings)
        static_cast<ConfigOptionStrings *>(opt)->values.resize(want);
    else
        vec->resize(want, def);
}

// Resize one already-fetched option to the length its cardinality implies; Scalar/Custom (want 0) are left alone.
static void resize_to_cardinality(ConfigOption *opt, const std::string &key, const AxisCounts &n)
{
    const size_t want = expected_size(cardinality_of(key), n);
    if (want == 0)
        return;
    if (opt != nullptr && opt->is_vector() && is_rack_slot_length(key, static_cast<const ConfigOptionVectorBase *>(opt)->size(), n))
        return; // one value per hotend rack slot: keep it whole
    resize_option(opt, want, key);
}

// Per-key sizer: look the option up, then apply the same rule as enforce_cardinality.
void resize_to_cardinality(ConfigBase &config, const std::string &key, const AxisCounts &n)
{
    resize_to_cardinality(config.option(key, false), key, n);
}

// ===================== DynamicPrintConfig entry points (declared in PrintConfig.hpp) =====================

void DynamicPrintConfig::enforce_cardinality()
{
    const AxisCounts n = axis_counts(*this);
    for (auto it = this->cbegin(); it != this->cend(); ++it)
        resize_to_cardinality(it->second.get(), it->first, n);
}

// The variant expansion indexes these through get_at(), which an empty vector cannot serve: the expansion's
// own count sources, and the per-extruder lists it reads that no cardinality sizes. An empty option takes its
// schema default, extended to the length it should have; one whose default is empty too stays empty, and the
// expansion skips it. filament_self_index is not among them: when it is empty the lookups fall back to the
// variant list's own order, which no default can match.
void DynamicPrintConfig::size_empty_expansion_inputs()
{
    const auto size_if_empty = [this](const std::string &key, size_t want) {
        auto *vec = dynamic_cast<ConfigOptionVectorBase *>(this->option(key, false));
        if (vec == nullptr || !vec->empty() || want == 0)
            return;
        const ConfigOptionDef *def     = print_config_def.get(key);
        const auto            *def_vec = def == nullptr ? nullptr : dynamic_cast<const ConfigOptionVectorBase *>(def->default_value.get());
        if (def_vec != nullptr && !def_vec->empty())
            vec->resize(want, def_vec);
    };

    for (const char *key : { "printer_extruder_variant", "printer_extruder_id", "print_extruder_variant", "print_extruder_id",
                             "filament_extruder_variant" })
        size_if_empty(key, 1);

    const AxisCounts n = axis_counts(*this);
    size_if_empty("nozzle_volume_type", n.extruders);
    size_if_empty("extruder_variant_list", n.extruders);
    size_if_empty("extruder_type", n.extruders);
    for (const std::set<std::string> *keys :
         { &printer_options_with_variant_1, &printer_options_with_variant_2, &print_options_with_variant })
        for (const std::string &key : *keys)
            size_if_empty(key, expected_size(cardinality_of(key), n));
}

t_config_option_keys DynamicPrintConfig::size_flush_volumes_matrix()
{
    const auto *matrix = this->option<ConfigOptionFloats>("flush_volumes_matrix");
    const auto *mult   = this->option<ConfigOptionFloats>("flush_multiplier");
    if (matrix == nullptr || mult == nullptr)
        return {};

    const AxisCounts n = axis_counts(*this);
    const bool misshapen = n.filaments > 1 ? matrix->size() != n.filaments * n.filaments * n.extruders || mult->size() != n.extruders
                                           : matrix->size() < n.extruders;
    if (!misshapen)
        return {};

    const auto before = std::make_tuple(matrix->values, mult->values, this->option<ConfigOptionFloats>("flush_volumes_vector", true)->values);
    resize_flush_volumes_matrix(*this, n.filaments, n.extruders);

    t_config_option_keys repaired;
    if (this->option<ConfigOptionFloats>("flush_volumes_matrix")->values != std::get<0>(before))
        repaired.emplace_back("flush_volumes_matrix");
    if (this->option<ConfigOptionFloats>("flush_multiplier")->values != std::get<1>(before))
        repaired.emplace_back("flush_multiplier");
    if (this->option<ConfigOptionFloats>("flush_volumes_vector")->values != std::get<2>(before))
        repaired.emplace_back("flush_volumes_vector");
    return repaired;
}

void DynamicPrintConfig::enforce_per_filament_cardinality()
{
    const AxisCounts n = axis_counts(*this);
    for (const std::string &key : plain_per_filament_options())
        resize_to_cardinality(this->option(key, false), key, n);
}

// Legacy per-key shim on the set_num_extruders path: the length param_name should have for extruder_nums
// extruders. New code should prefer enforce_cardinality() / expected_size().
size_t DynamicPrintConfig::get_parameter_size(const std::string &param_name, size_t extruder_nums)
{
    // The caller has already rebuilt the variant lists for extruder_nums, so they are authoritative here and
    // the base-count floor must not read the extruder arrays still waiting to be resized.
    AxisCounts n = raw_axis_counts(*this);
    n.extruders  = extruder_nums;
    const size_t size = expected_size(cardinality_of(param_name), n);

    // expected_size returns 0 for Scalar/Custom, but the caller resizes to the result, so fall back to the
    // extruder count (historical behavior) instead of clearing the option with resize(0).
    return size != 0 ? size : extruder_nums;
}

} // namespace Slic3r
