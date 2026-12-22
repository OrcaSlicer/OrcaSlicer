#include "ProjectProcessSettings.hpp"

#include "Config.hpp"
#include "Exception.hpp"
#include "I18N.hpp"
#include "PlatePrintSetup.hpp"
#include "PrintConfig.hpp"

#include <boost/log/trivial.hpp>
#include <boost/uuid/uuid.hpp>
#include <boost/uuid/uuid_generators.hpp>
#include <boost/uuid/uuid_io.hpp>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {
constexpr size_t shared_capacity = 256;

[[noreturn]] void unsupported(const std::string& key)
{
    BOOST_LOG_TRIVIAL(error) << "Cannot restore project or stage print setting " << key;
    throw RuntimeError(_u8L("This project's print settings can't be restored by this version of Porca."));
}

std::string option_text(const DynamicPrintConfig& config, const char* key)
{
    const auto* option = config.option(key);
    return option ? option->serialize() : std::string{};
}

std::string preset_name(const DynamicPrintConfig& config)
{
    const auto* option = config.option<ConfigOptionString>("print_settings_id");
    return option ? option->value : std::string{};
}

bool compatible(const DynamicPrintConfig& config, const SharedProcessSetup& shared)
{
    return config.has("printer_settings_id") && config.has("nozzle_diameter") && !shared.printer.empty() &&
        option_text(config, "printer_settings_id") == shared.printer && option_text(config, "nozzle_diameter") == shared.nozzles;
}

// The plate's fallback and the settings its source supplies above it.
DynamicPrintConfig inherited_settings(const PlatePrintSetup& setup, const ProcessSettingsScopes& catalog, const std::string& stage)
{
    const auto& process = setup.process;
    auto result = process.base();
    if (process.source() == ProcessSource::Linked) {
        const auto shared = catalog.shared.find(process.shared());
        if (shared == catalog.shared.end() || !compatible(setup.config, shared->second)) unsupported("shared printer");
        result.apply(shared->second.settings);
    } else if (process.source() == ProcessSource::Following) {
        result.apply(catalog.project);
        const auto found = catalog.stages.find(stage);
        if (found != catalog.stages.end()) result.apply(found->second);
    }
    return result;
}

DynamicPrintConfig resolved_settings(const PlatePrintSetup& setup, const ProcessSettingsScopes& catalog, const std::string& stage)
{
    auto result = inherited_settings(setup, catalog, stage);
    result.apply(setup.process.overrides());
    return result;
}

// Brings a plate's config to its cascade values. Only values that change are
// written and checked, so a plate that already has its values reports no errors.
PlateProcessEdit resolve_plate(const PlateProcessCascade& plate, const ProcessSettingsScopes& catalog)
{
    const auto values = resolved_settings(plate.setup, catalog, plate.stage);
    DynamicPrintConfig changes;
    for (const auto& key : values.keys()) {
        const auto* current = plate.options.option(key);
        if (!current) current = plate.setup.config.option(key);
        if (!current || *current != *values.option(key)) changes.set_key_value(key, values.option(key)->clone());
    }
    auto result = prepare_plate_process_edit(plate.setup.config, plate.options, changes);
    // A plate keeping its values is not checked; an older conflict is not this edit's.
    if (changes.empty()) result.errors.clear();
    return result;
}

bool contains(const std::vector<std::string>& keys, const std::string& key)
{
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

DynamicPrintConfig effective_settings(const PlateProcessCascade& plate, const ProcessSettingsScopes& catalog)
{
    auto config = plate.setup.config;
    config.apply(resolved_settings(plate.setup, catalog, plate.stage));
    config.apply(plate.options);
    return config;
}

// A batch starts from the selected plates' actual effective values.
ProcessScopeView batch_view(const std::vector<PlateProcessCascade>& plates, const ProcessSettingsScopes& catalog,
                            const DynamicPrintConfig& draft)
{
    ProcessScopeView result;
    if (plates.empty()) return result;
    result.inherited = effective_settings(plates.front(), catalog);
    for (size_t i = 1; i < plates.size(); ++i) {
        const auto other = effective_settings(plates[i], catalog);
        for (const auto& key : plate_process_edit_keys()) {
            const auto* first = result.inherited.option(key);
            const auto* value = other.option(key);
            if (first && (!value || *first != *value) && !contains(result.mixed_inherited, key))
                result.mixed_inherited.push_back(key);
        }
    }
    result.values = result.inherited;
    result.values.apply(draft);
    for (const auto& key : result.mixed_inherited) if (!draft.has(key)) result.mixed.push_back(key);
    return result;
}

// An existing project (empty `stage`) or stage editor.
ProcessScopeView scope_view(const std::vector<PlateProcessCascade>& plates, const ProcessSettingsScopes& catalog,
                            const std::string& stage)
{
    // The Project editor shows project defaults, not any stage's; its baseline is
    // each plate's preset. A Stage editor's baseline includes the project defaults.
    auto shown = catalog;
    auto parent = catalog;
    if (stage.empty()) {
        shown.stages.clear();
        parent = {};
    } else
        parent.stages.erase(stage);
    // Only the first plate's complete settings are shown; the others are compared.
    struct Member
    {
        const DynamicPrintConfig* config;
        DynamicPrintConfig values;
        DynamicPrintConfig inherited;
    };
    std::vector<Member> members;
    for (const auto& plate : plates)
        if (stage.empty() || plate.stage == stage)
            members.push_back({&plate.setup.config, inherited_settings(plate.setup, shown, stage),
                               inherited_settings(plate.setup, parent, stage)});
    ProcessScopeView result;
    if (members.empty()) return result;
    auto mixed = [&members](bool baseline) {
        // A setting outside a plate's cascade keeps the plate's configured value.
        auto option = [baseline](const Member& member, const std::string& key) {
            const auto* value = (baseline ? member.inherited : member.values).option(key);
            return value ? value : member.config->option(key);
        };
        std::vector<std::string> keys;
        for (const auto& key : plate_process_edit_keys()) {
            const auto* first = option(members.front(), key);
            if (first && std::any_of(members.begin(), members.end(), [&](const Member& member) {
                const auto* value = option(member, key);
                return !value || *value != *first;
            })) keys.push_back(key);
        }
        return keys;
    };
    result.mixed = mixed(false);
    result.mixed_inherited = mixed(true);
    result.values = *members.front().config;
    result.values.apply(members.front().values);
    result.inherited = *members.front().config;
    result.inherited.apply(members.front().inherited);
    return result;
}

void reject(ProcessSettingsEdit& edit, int plate, const PlateProcessEdit& resolved)
{
    edit.status = ProcessSettingsEdit::Status::Rejected;
    edit.plate = plate;
    edit.key = resolved.errors.begin()->first;
    edit.error = resolved.errors.begin()->second;
}

// How the part should print. A kept value is checked against the new printer;
// layer height stays only within its nozzle's limits.
constexpr const char* printer_change_kept[] = {
    // Walls
    "wall_loops", "alternate_extra_wall", "detect_thin_wall", "wall_generator", "wall_sequence", "wall_direction",
    "is_infill_first", "only_one_wall_top", "only_one_wall_first_layer", "precise_outer_wall",
    "extra_perimeters_on_overhangs", "overhang_reverse", "overhang_reverse_internal_only", "overhang_reverse_threshold",
    "detect_overhang_wall", "unsupported_wall_last", "make_overhang_printable", "make_overhang_printable_angle",
    "make_overhang_printable_hole_size", "reduce_crossing_wall", "max_travel_detour_distance",
    // Top and bottom shells
    "top_shell_layers", "top_shell_thickness", "bottom_shell_layers", "bottom_shell_thickness", "top_surface_pattern",
    "bottom_surface_pattern", "top_surface_density", "bottom_surface_density", "top_surface_fill_order",
    "bottom_surface_fill_order", "top_surface_expansion", "top_surface_expansion_direction", "top_surface_expansion_margin",
    "top_layer_direction", "bottom_layer_direction", "center_of_surface_pattern", "top_color_penetration_layers",
    "bottom_color_penetration_layers", "ensure_vertical_shell_thickness", "interface_shells", "infill_complete_top",
    "top_bottom_infill_wall_overlap",
    // Infill
    "sparse_infill_density", "sparse_infill_pattern", "sparse_infill_strategy", "sparse_infill_smooth_factor",
    "internal_solid_infill_pattern",
    "infill_direction", "solid_infill_direction", "align_infill_direction_to_model", "symmetric_infill_y_axis",
    "infill_shift_step", "infill_overhang_angle", "infill_anchor", "infill_anchor_max", "infill_combination",
    "infill_combination_max_layer_height", "infill_wall_overlap", "infill_lock_depth", "minimum_sparse_infill_area",
    "fill_multiline", "gyroid_optimized", "lateral_lattice_angle_1", "lateral_lattice_angle_2", "lightning_overhang_angle",
    "lightning_prune_angle", "lightning_straightening_angle", "adaptive_infill_mode", "adaptive_infill_gradient",
    "adaptive_infill_interior_density", "separated_infills", "skin_infill_density", "skin_infill_depth",
    "skeleton_infill_density", "detect_narrow_internal_solid_infill", "gap_fill_target",
    // Bridges
    "bridge_angle", "internal_bridge_angle", "relative_bridge_angle", "bridge_density", "internal_bridge_density",
    "thick_bridges", "thick_internal_bridges", "enable_extra_bridge_layer", "dont_filter_internal_bridges",
    "counterbore_hole_bridging",
    // Layers and shape
    "layer_height", "precise_z_height", "slicing_mode", "slice_closing_radius", "hole_to_polyhole",
    "hole_to_polyhole_max_edges", "hole_to_polyhole_threshold", "hole_to_polyhole_twisted", "zaa_enabled", "zaa_min_z",
    "zaa_minimize_perimeter_height", "zaa_dont_alternate_fill_direction", "range_spiral_mode",
    // Seams
    "seam_position", "seam_gap", "staggered_inner_seams", "seam_slope_type", "seam_slope_conditional",
    "seam_slope_entire_loop", "seam_slope_inner_walls", "seam_slope_min_length", "seam_slope_start_height",
    "seam_slope_steps", "scarf_angle_threshold", "scarf_overhang_threshold",
    // Ironing and fuzzy skin
    "ironing_type", "ironing_pattern", "ironing_angle", "ironing_angle_fixed", "ironing_expansion", "ironing_inset",
    "fuzzy_skin", "fuzzy_skin_mode", "fuzzy_skin_noise_type", "fuzzy_skin_first_layer", "fuzzy_skin_thickness",
    "fuzzy_skin_point_distance", "fuzzy_skin_scale", "fuzzy_skin_octaves", "fuzzy_skin_persistence",
    "fuzzy_skin_ripples_per_layer", "fuzzy_skin_ripple_offset", "fuzzy_skin_layers_between_ripple_offset",
    // Supports and raft
    "enable_support", "support_type", "support_style", "support_threshold_angle", "support_threshold_overlap",
    "support_on_build_plate_only", "support_critical_regions_only", "support_remove_small_overhang", "bridge_no_support", "max_bridge_length", "support_angle", "support_base_pattern",
    "support_base_pattern_spacing", "support_expansion", "support_object_xy_distance", "support_object_first_layer_gap",
    "support_top_z_distance", "support_bottom_z_distance", "support_interface_top_layers", "support_interface_bottom_layers",
    "support_interface_pattern", "support_interface_spacing", "support_bottom_interface_spacing",
    "support_interface_loop_pattern", "support_interface_not_for_body", "support_ironing", "support_ironing_pattern",
    "independent_support_layer_height", "raft_layers", "raft_contact_distance", "raft_expansion", "raft_first_layer_density",
    "raft_first_layer_expansion", "tree_support_wall_count", "tree_support_tip_diameter", "tree_support_top_rate",
    "tree_support_angle_slow", "tree_support_branch_angle", "tree_support_branch_angle_organic",
    "tree_support_branch_distance", "tree_support_branch_distance_organic", "tree_support_branch_diameter",
    "tree_support_branch_diameter_organic", "tree_support_branch_diameter_angle", "tree_support_auto_brim",
    "tree_support_brim_width",
    // Brim and skirt
    "brim_type", "brim_width", "brim_object_gap", "brim_ears_detection_length", "brim_ears_max_angle",
    "brim_ears_outer_only", "brim_use_efc_outline", "combine_brims", "extra_brim_width", "skirt_start_angle",
    // Multi-material structure and purging
    "interlocking_beam", "interlocking_beam_layer_count", "interlocking_beam_width", "interlocking_boundary_avoidance",
    "interlocking_depth", "interlocking_orientation", "mmu_segmented_region_interlocking_depth",
    "mmu_segmented_region_max_width", "flush_into_infill", "flush_into_objects", "flush_into_support",
};

// Tuned to a printer, nozzle or material: the new printer's process preset decides.
constexpr const char* printer_change_reset[] = {
    // Line widths
    "line_width", "initial_layer_line_width", "outer_wall_line_width", "inner_wall_line_width", "top_surface_line_width",
    "sparse_infill_line_width", "internal_solid_infill_line_width", "support_line_width", "bridge_line_width",
    "skin_infill_line_width", "skeleton_infill_line_width",
    // First layer
    "initial_layer_print_height", "initial_layer_min_bead_width", "elefant_foot_compensation",
    "elefant_foot_compensation_layers", "elefant_foot_layers_density",
    // Flow
    "print_flow_ratio", "set_other_flow_ratios", "first_layer_flow_ratio", "outer_wall_flow_ratio", "inner_wall_flow_ratio",
    "overhang_flow_ratio", "sparse_infill_flow_ratio", "internal_solid_infill_flow_ratio", "bottom_solid_infill_flow_ratio",
    "gap_fill_flow_ratio", "support_flow_ratio", "support_interface_flow_ratio", "bridge_flow", "internal_bridge_flow",
    "brim_flow_ratio", "scarf_joint_flow_ratio", "ironing_flow", "support_ironing_flow",
    "small_area_infill_flow_compensation", "ironing_spacing", "support_ironing_spacing",
    // Speed, acceleration and wipes
    "enable_volumetric_speeds", "accel_to_decel_enable", "accel_to_decel_factor", "slow_down_layers", "ironing_speed", "scarf_joint_speed",
    "wipe_speed", "role_based_wipe_speed", "wipe_on_loops", "wipe_before_external_loop", "retract_after_outer_wall", "wipe_inward",
    "wipe_inward_distance",
    // Dimensional compensation
    "xy_hole_compensation", "xy_contour_compensation",
    // Wall generator tuning and resolution
    "min_bead_width", "min_feature_size", "min_length_factor", "wall_distribution_count", "wall_transition_angle",
    "wall_transition_filter_deviation", "wall_transition_length", "wall_maximum_deviation", "wall_maximum_resolution",
    "min_width_top_surface", "filter_out_gap_fill",
    // Toolchanger and belt printer hardware
    "toolchange_ordering", "toolchange_cyclic_first_layer", "belt_purge_tower_object", "belt_purge_tower_width",
    "leading_brim_length",
    // Non-planar top surfaces: safe angles and heights depend on the toolhead's clearance
    "use_nonplanar_layers", "nonplanar_layers_angle", "nonplanar_layers_height", "set_nonplanar_top_surface_flow_ratio",
    "nonplanar_top_surface_flow_ratio", "set_nonplanar_top_surface_direction", "nonplanar_top_surface_direction",
};

PrinterChangeRule printer_change_rule(const std::string& key)
{
    static const std::map<std::string, PrinterChangeRule> rules(printer_change_rules().begin(), printer_change_rules().end());
    const auto found = rules.find(key);
    return found == rules.end() ? PrinterChangeRule::Reset : found->second;
}

bool same_printer(const DynamicPrintConfig& plate, const DynamicPrintConfig& printer)
{
    const auto name = option_text(plate, "printer_settings_id");
    return !name.empty() && name == option_text(printer, "printer_settings_id") &&
        option_text(plate, "nozzle_diameter") == option_text(printer, "nozzle_diameter");
}
} // namespace

void ProjectProcessSettings::detach(PlatePrintSetup& setup, const ProcessSettingsScopes& catalog, const std::string& stage)
{
    auto& process = setup.process;
    const auto values = resolved_settings(setup, catalog, stage);
    for (const auto& key : values.keys()) {
        const auto* base = process.m_base.option(key);
        if (!base || *base != *values.option(key) || process.m_overrides.has(key))
            process.m_overrides.set_key_value(key, values.option(key)->clone());
    }
    process.m_source = ProcessSource::Independent;
    process.m_shared.clear();
}

void ProjectProcessSettings::initialize(PlateProcess& process, const DynamicPrintConfig& config,
                                        const DynamicPrintConfig& preset, const DynamicPrintConfig& options)
{
    if (process.initialized()) return;
    for (const auto& key : plate_process_edit_keys()) {
        const auto* current = options.option(key);
        if (!current) current = config.option(key);
        if (!current) continue;
        const auto* base = preset.option(key);
        process.m_base.set_key_value(key, (base ? base : current)->clone());
        // Missing presets cannot establish which old values were intentional edits.
        if (!base || options.has(key) || *base != *current)
            process.m_overrides.set_key_value(key, current->clone());
    }
}

std::string ProjectProcessSettings::saved_catalog() const
{
    return m_catalog.empty() ? std::string{} : m_catalog.serialize();
}

ProcessSettingsScopes ProjectProcessSettings::read_catalog(const std::string& saved, const std::vector<WorkspaceStage>& stages,
                                                           const std::vector<const PlatePrintSetup*>& plates)
{
    auto catalog = ProcessSettingsScopes::deserialize(saved);
    for (const auto& entry : catalog.stages)
        if (std::none_of(stages.begin(), stages.end(), [&](const auto& stage) { return stage.id == entry.first; })) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": print settings belong to missing stage " << entry.first;
            throw RuntimeError(_u8L("This project's print settings are damaged and can't be opened."));
        }
    for (const auto* plate : plates)
        if (plate->process.source() == ProcessSource::Linked) inherited_settings(*plate, catalog, {});
    return catalog;
}

PlateProcessCascade ProjectProcessSettings::cascade(int plate) const
{
    PlateProcessCascade result{m_plates.plate_setup(plate), m_plates.plate_options(plate), m_plates.plate_stage(plate)};
    auto& setup = result.setup;
    if (setup.empty() || setup.process.initialized()) return result;
    const auto* preset = m_plates.process_preset(preset_name(setup.config));
    initialize(setup.process, setup.config, preset ? *preset : DynamicPrintConfig{}, result.options);
    // Without existing project or stage settings, there is nothing to follow.
    if (m_catalog.project.empty() && m_catalog.stages.empty()) setup.process.m_source = ProcessSource::Independent;
    return result;
}

std::vector<PlateProcessCascade> ProjectProcessSettings::cascades() const
{
    std::vector<PlateProcessCascade> result;
    for (int i = 0; i < m_plates.plate_count(); ++i) result.push_back(cascade(i));
    return result;
}

PlatePrintSetup ProjectProcessSettings::setup(int plate) const { return cascade(plate).setup; }

DynamicPrintConfig ProjectProcessSettings::inherited(int plate) const
{
    const auto plate_cascade = cascade(plate);
    return inherited_settings(plate_cascade.setup, m_catalog, plate_cascade.stage);
}

ProcessValueSource ProjectProcessSettings::source_of(int plate, const std::string& key) const
{
    const auto& process = m_plates.plate_setup(plate).process;
    if (process.source() == ProcessSource::Linked) {
        const auto shared = m_catalog.shared.find(process.shared());
        if (shared != m_catalog.shared.end() && (key.empty() || shared->second.settings.has(key)))
            return {ProcessValueSource::Layer::Shared, shared->second.name};
    } else if (process.source() == ProcessSource::Following) {
        const auto& stage = m_plates.plate_stage(plate);
        const auto found = m_catalog.stages.find(stage);
        if (key.empty()) {
            if (!m_catalog.project.empty() || found != m_catalog.stages.end()) return {ProcessValueSource::Layer::Project, {}};
        } else if (found != m_catalog.stages.end() && found->second.has(key))
            return {ProcessValueSource::Layer::Stage, stage};
        else if (m_catalog.project.has(key))
            return {ProcessValueSource::Layer::Project, {}};
    }
    return {};
}

const SharedProcessSetup* ProjectProcessSettings::linked(int plate) const
{
    const auto& process = m_plates.plate_setup(plate).process;
    const auto found = m_catalog.shared.find(process.shared());
    return process.source() == ProcessSource::Linked && found != m_catalog.shared.end() ? &found->second : nullptr;
}

bool ProjectProcessSettings::can_link(int plate, const std::string& shared) const
{
    const auto found = m_catalog.shared.find(shared);
    return found != m_catalog.shared.end() && compatible(m_plates.plate_setup(plate).config, found->second);
}

bool ProjectProcessSettings::can_share() const { return m_catalog.shared.size() < shared_capacity; }

size_t ProjectProcessSettings::followers(const std::string& shared) const
{
    size_t count = 0;
    for (int i = 0; i < m_plates.plate_count(); ++i)
        if (m_plates.plate_setup(i).process.shared() == shared) ++count;
    return count;
}

bool ProjectProcessSettings::accepts_stage(int plate, const std::string& stage) const
{
    if (m_catalog.project.empty() && m_catalog.stages.empty()) return true;
    auto moved = cascade(plate);
    moved.stage = stage;
    return resolve_plate(moved, m_catalog).errors.empty();
}

ProcessScopeView ProjectProcessSettings::view(ProcessSettingsTarget target, int plate) const
{
    if (target == ProcessSettingsTarget::Shared) {
        const auto* shared = linked(plate);
        if (!shared) return {};
        const auto setup = this->setup(plate);
        ProcessScopeView view;
        view.inherited = setup.config;
        view.inherited.apply(setup.process.base());
        view.values = view.inherited;
        view.values.apply(shared->settings);
        return view;
    }
    auto plates = cascades();
    // The editors compare inherited values; a plate's native options are its own.
    for (auto& entry : plates) entry.options.clear();
    return scope_view(plates, m_catalog, target == ProcessSettingsTarget::Stage ? m_plates.plate_stage(plate) : std::string{});
}

ProcessScopeView ProjectProcessSettings::view(const ProcessSettingsBatch& batch) const
{
    return batch_view(batch.m_source, batch.m_catalog, batch.draft);
}

DynamicPrintConfig ProjectProcessSettings::settings(ProcessSettingsTarget target, int plate) const
{
    switch (target) {
    case ProcessSettingsTarget::Plate: break;
    case ProcessSettingsTarget::Project: return m_catalog.project;
    case ProcessSettingsTarget::Shared: {
        const auto* shared = linked(plate);
        return shared ? shared->settings : DynamicPrintConfig{};
    }
    case ProcessSettingsTarget::Stage: {
        const auto stage = m_catalog.stages.find(m_plates.plate_stage(plate));
        return stage == m_catalog.stages.end() ? DynamicPrintConfig{} : stage->second;
    }
    }
    return {};
}

ProcessSettingsEdit ProjectProcessSettings::resolve(std::vector<PlateProcessCascade> plates, ProcessSettingsScopes catalog) const
{
    ProcessSettingsEdit edit;
    for (int i = 0; i < int(plates.size()); ++i) {
        auto resolved = resolve_plate(plates[i], catalog);
        if (!resolved.errors.empty()) {
            reject(edit, i, resolved);
            return edit;
        }
        // Clearing a native plate value changes the plate even when its config already matches.
        const bool changed = resolved.changed || !(resolved.overrides == m_plates.plate_options(i));
        plates[i].setup.config = std::move(resolved.config);
        edit.m_writes.push_back({i, std::move(plates[i].setup), std::move(resolved.overrides), changed});
    }
    edit.status = ProcessSettingsEdit::Status::Ready;
    edit.m_catalog = std::move(catalog);
    return edit;
}

ProcessSettingsEdit ProjectProcessSettings::prepare(ProcessSettingsTarget target, int plate, const std::string& key,
                                                    const ConfigOption* value) const
{
    try {
        auto plates = cascades();
        auto catalog = m_catalog;
        auto& current = plates.at(plate);
        if (target == ProcessSettingsTarget::Stage && current.stage.empty()) return {};
        if (target == ProcessSettingsTarget::Shared && !linked(plate)) return {};
        auto& patch = target == ProcessSettingsTarget::Project ? catalog.project :
            target == ProcessSettingsTarget::Stage ? catalog.stages[current.stage] :
            target == ProcessSettingsTarget::Shared ? catalog.shared.at(current.setup.process.shared()).settings :
            current.setup.process.m_overrides;
        if (key.empty()) patch.clear();
        else if (value) patch.set_key_value(key, value->clone());
        else patch.erase(key);
        if (target == ProcessSettingsTarget::Plate && !value) {
            if (key.empty()) for (const auto& option : plate_process_edit_keys()) current.options.erase(option);
            else current.options.erase(key);
        }
        return resolve(std::move(plates), std::move(catalog));
    } catch (const std::exception&) {
        ProcessSettingsEdit edit;
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
        return edit;
    }
}

ProcessSettingsEdit ProjectProcessSettings::prepare(const ProcessSettingsBatch& batch) const
{
    try {
        auto plates = cascades();
        // Every chosen value is an explicit plate choice, including a value equal
        // to today's shared value. Future shared edits must not undo a batch edit.
        for (int i : batch.plates) plates.at(i).setup.process.m_overrides.apply(batch.draft);
        return resolve(std::move(plates), m_catalog);
    } catch (const std::exception&) {
        ProcessSettingsEdit edit;
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
        return edit;
    }
}

DynamicPrintConfig ProjectProcessSettings::copy_print_settings(int plate) const
{
    const auto effective = effective_settings(cascade(plate), m_catalog);
    DynamicPrintConfig values;
    for (const auto& key : plate_process_edit_keys()) {
        if (const auto* value = effective.option(key))
            values.set_key_value(key, value->clone());
    }
    return values;
}

ProcessSettingsEdit ProjectProcessSettings::prepare_paste(int plate, const DynamicPrintConfig& copied) const
{
    ProcessSettingsEdit edit;
    auto current = cascade(plate);
    DynamicPrintConfig changes;
    for (const auto& key : copied.keys()) {
        const auto* value = copied.option(key);
        const auto* existing = current.options.option(key);
        if (!existing) existing = current.setup.config.option(key);
        if (!existing || *existing != *value) changes.set_key_value(key, value->clone());
    }
    if (!changes.empty()) {
        auto result = prepare_plate_process_edit(current.setup.config, current.options, changes);
        if (!result.errors.empty()) {
            reject(edit, plate, result);
            return edit;
        }
        current.setup.process.m_overrides.apply(changes);
        current.setup.config = std::move(result.config);
        edit.m_writes.push_back({plate, std::move(current.setup), std::move(result.overrides), true});
    }
    edit.m_catalog = m_catalog;
    edit.status = ProcessSettingsEdit::Status::Ready;
    return edit;
}

ProcessSettingsEdit ProjectProcessSettings::prepare_share(int plate, const std::string& name) const
{
    try {
        auto plates = cascades();
        auto catalog = m_catalog;
        auto& setup = plates.at(plate).setup;
        SharedProcessSetup shared{name, option_text(setup.config, "printer_settings_id"),
                                  option_text(setup.config, "nozzle_diameter"), option_text(setup.config, "print_settings_id"),
                                  resolved_settings(setup, catalog, plates[plate].stage)};
        if (!compatible(setup.config, shared)) unsupported("shared printer");
        const auto id = boost::uuids::to_string(boost::uuids::random_generator()());
        catalog.shared.emplace(id, std::move(shared));
        setup.process.m_source = ProcessSource::Linked;
        setup.process.m_shared = id;
        setup.process.m_overrides.clear();
        return resolve(std::move(plates), std::move(catalog));
    } catch (const std::exception&) {
        ProcessSettingsEdit edit;
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
        return edit;
    }
}

ProcessSettingsEdit ProjectProcessSettings::prepare_link(int plate, const std::string& shared) const
{
    if (!can_link(plate, shared)) return {};
    try {
        auto plates = cascades();
        auto& current = plates.at(plate);
        // Converting old project/stage following is explicit and preserves its values.
        if (current.setup.process.source() == ProcessSource::Following) detach(current.setup, m_catalog, current.stage);
        current.setup.process.m_source = ProcessSource::Linked;
        current.setup.process.m_shared = shared;
        return resolve(std::move(plates), m_catalog);
    } catch (const std::exception&) {
        ProcessSettingsEdit edit;
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
        return edit;
    }
}

ProcessSettingsEdit ProjectProcessSettings::prepare_detach(int plate) const
{
    try {
        auto plates = cascades();
        auto& current = plates.at(plate);
        detach(current.setup, m_catalog, current.stage);
        return resolve(std::move(plates), m_catalog);
    } catch (const std::exception&) {
        ProcessSettingsEdit edit;
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
        return edit;
    }
}

ProcessSettingsEdit ProjectProcessSettings::prepare_reset(int plate) const
{
    ProcessSettingsEdit edit;
    try {
        auto checked = cascade(plate);
        checked.setup.process.m_overrides.clear();
        for (const auto& key : plate_process_edit_keys()) checked.options.erase(key);
        auto resolved = resolve_plate(checked, m_catalog);
        if (!resolved.errors.empty()) {
            reject(edit, plate, resolved);
            return edit;
        }
        // The stored setup keeps its own cascade state: an older setup stays uninitialized.
        auto setup = m_plates.plate_setup(plate);
        setup.process.m_overrides.clear();
        setup.config.apply(inherited_settings(checked.setup, m_catalog, checked.stage));
        const bool changed = resolved.changed || !(checked.options == m_plates.plate_options(plate));
        edit.m_writes.push_back({plate, std::move(setup), std::move(checked.options), changed});
        edit.m_catalog = m_catalog;
        edit.status = ProcessSettingsEdit::Status::Ready;
    } catch (const std::exception&) {
        edit.status = ProcessSettingsEdit::Status::Unresolvable;
    }
    return edit;
}

bool ProjectProcessSettings::apply(ProcessSettingsEdit edit, const std::function<void()>& show)
{
    if (!edit.ready() || m_writing) return false;
    std::vector<ProcessSettingsEdit::Write> previous;
    for (const auto& write : edit.m_writes)
        previous.push_back({write.plate, m_plates.plate_setup(write.plate), m_plates.plate_options(write.plate), false});
    auto previous_catalog = m_catalog;
    struct Writing
    {
        bool& flag;
        explicit Writing(bool& flag) : flag(flag) { flag = true; }
        ~Writing() { flag = false; }
    };
    try {
        Writing writing(m_writing);
        m_catalog = std::move(edit.m_catalog);
        for (auto& write : edit.m_writes) {
            m_plates.plate_setup(write.plate) = std::move(write.setup);
            m_plates.plate_options(write.plate) = std::move(write.options);
            if (write.changed) m_plates.invalidate_plate(write.plate);
        }
        if (show) show();
    } catch (const std::exception&) {
        m_catalog = std::move(previous_catalog);
        for (auto& write : previous) {
            m_plates.plate_setup(write.plate) = std::move(write.setup);
            m_plates.plate_options(write.plate) = std::move(write.options);
        }
        return false;
    }
    return true;
}

bool ProjectProcessSettings::refresh()
{
    if (m_catalog.empty()) return true;
    // Unlike an edit, membership has already changed: resolution errors propagate.
    auto edit = resolve(cascades(), m_catalog);
    return edit.ready() && apply(std::move(edit));
}

ProcessSettingsBatch ProjectProcessSettings::begin_batch(const std::vector<int>& plates) const
{
    ProcessSettingsBatch batch;
    for (int index : plates) {
        if (index < 0 || index >= m_plates.plate_count()) continue;
        batch.plates.push_back(index);
        batch.m_source.push_back(cascade(index));
    }
    batch.m_catalog = m_catalog;
    return batch;
}

bool ProjectProcessSettings::batch_current(const ProcessSettingsBatch& batch) const
{
    if (m_catalog.serialize() != batch.m_catalog.serialize()) return false;
    for (size_t n = 0; n < batch.plates.size(); ++n) {
        const int i = batch.plates[n];
        if (i >= m_plates.plate_count()) return false;
        const auto& source = batch.m_source[n];
        if (setup(i).serialize() != source.setup.serialize() || !(m_plates.plate_options(i) == source.options) ||
            m_plates.plate_stage(i) != source.stage)
            return false;
    }
    return true;
}

std::optional<PlateProcessEdit> ProjectProcessSettings::record(int plate, const DynamicPrintConfig& edited,
                                                               const DynamicPrintConfig* preset)
{
    auto& setup = m_plates.plate_setup(plate);
    auto& process = setup.process;
    if (!process.initialized()) return std::nullopt;
    const auto& stage = m_plates.plate_stage(plate);
    if (process.m_source == ProcessSource::Linked) {
        const auto shared = m_catalog.shared.find(process.m_shared);
        if (shared == m_catalog.shared.end() || !compatible(edited, shared->second)) detach(setup, m_catalog, stage);
    }
    if (!preset) {
        const auto parent = inherited_settings(setup, m_catalog, stage);
        for (const auto& key : plate_process_edit_keys()) {
            const auto* next = edited.option(key);
            const auto* old = setup.config.option(key);
            if (!next || !old || *next == *old) continue;
            if (process.m_source == ProcessSource::Following && parent.has(key) && *next == *parent.option(key))
                process.m_overrides.erase(key);
            else
                process.m_overrides.set_key_value(key, next->clone());
        }
        return std::nullopt;
    }
    // A preset switch loads raw preset values, which are not edits. Replace only
    // the plate's fallback and show the values its cascade resolves to.
    if (process.m_source == ProcessSource::Linked) detach(setup, m_catalog, stage);
    for (const auto& key : plate_process_edit_keys())
        if (const auto* value = preset->option(key)) process.m_base.set_key_value(key, value->clone());
    PlateProcessCascade switched{setup, m_plates.plate_options(plate), stage};
    switched.setup.config = edited;
    auto resolved = resolve_plate(switched, m_catalog);
    m_plates.plate_options(plate) = std::move(resolved.overrides);
    resolved.overrides.clear();
    return resolved;
}

void ProjectProcessSettings::record_option(int plate, const std::string& key, const ConfigOption* value)
{
    auto& process = m_plates.plate_setup(plate).process;
    if (!process.initialized() || !contains(plate_process_edit_keys(), key)) return;
    if (value) process.m_overrides.set_key_value(key, value->clone());
    else process.m_overrides.erase(key);
}

PlatePrintSetup ProjectProcessSettings::derive(const JobSetupSource& source) const
{
    using Kind = JobSetupSource::Kind;
    switch (source.kind) {
    case Kind::Printer: {
        PlatePrintSetup setup;
        setup.process.m_source = ProcessSource::Independent;
        return setup;
    }
    case Kind::Copy: {
        // A new plate has no stage, so it takes the values its source resolves to outside one.
        auto setup = source.setup;
        if (setup.process.initialized()) {
            const auto resolved = prepare_plate_process_edit(setup.config, {}, resolved_settings(setup, m_catalog, {}));
            if (resolved.errors.empty()) setup.config = resolved.config;
            else setup.process.m_overrides.apply_only(setup.config, plate_process_edit_keys());
        }
        return setup;
    }
    case Kind::Import: {
        // Imported jobs keep their resolved intent rather than adopting this
        // project's defaults through foreign inheritance links.
        auto setup = source.setup;
        if (setup.empty()) return setup;
        auto& process = setup.process;
        initialize(process, setup.config, {}, source.options);
        process.m_overrides.apply_only(setup.config, plate_process_edit_keys());
        process.m_overrides.apply(source.options);
        for (const auto& key : process.m_overrides.keys())
            if (!contains(plate_process_edit_keys(), key)) process.m_overrides.erase(key);
        process.m_source = ProcessSource::Independent;
        process.m_shared.clear();
        return setup;
    }
    case Kind::Replan: {
        // A job keeps its own cascade and plate overrides. One moved to another
        // printer takes that printer's resolved settings: its cascade stays when
        // the process preset stayed, and otherwise starts from the new process
        // preset so only real differences become plate edits.
        auto setup = source.target;
        setup.config = source.printer ? *source.printer : source.setup.config;
        auto& process = setup.process;
        if (!source.printer || preset_name(*source.printer) == preset_name(source.setup.config)) {
            process.m_base = source.setup.process.base();
            process.m_overrides = source.setup.process.overrides();
        } else {
            process.m_base.clear();
            process.m_overrides.clear();
            const auto* preset = m_plates.process_preset(preset_name(setup.config));
            initialize(process, setup.config, preset ? *preset : DynamicPrintConfig{}, source.options);
        }
        return setup;
    }
    }
    return source.setup;
}

const std::vector<std::pair<std::string, PrinterChangeRule>>& printer_change_rules()
{
    static const auto rules = [] {
        std::vector<std::pair<std::string, PrinterChangeRule>> result;
        for (const char* key : printer_change_kept) result.emplace_back(key, PrinterChangeRule::Keep);
        for (const char* key : printer_change_reset) result.emplace_back(key, PrinterChangeRule::Reset);
        return result;
    }();
    return rules;
}

PrinterChangeReview review_printer_change(const DynamicPrintConfig& plate, const DynamicPrintConfig& printer,
                                          const std::function<bool(const std::string&)>& fits)
{
    PrinterChangeReview review;
    if (same_printer(plate, printer)) return review;
    DynamicPrintConfig kept;
    for (const auto& key : plate_process_edit_keys()) {
        const auto* value = plate.option(key);
        const auto* current = printer.option(key);
        if (!value || (current && *value == *current)) continue;
        if (printer_change_rule(key) == PrinterChangeRule::Keep) {
            review.kept.push_back(key);
            kept.set_key_value(key, value->clone());
        } else
            review.reset.push_back(key);
    }
    // The same checks as an edit: only problems the kept values bring are reported.
    if (!kept.empty()) review.invalid = prepare_plate_process_edit(printer, {}, kept).errors;
    if (const auto* filaments = plate.option<ConfigOptionStrings>("filament_settings_id"))
        for (size_t slot = 0; slot < filaments->values.size(); ++slot)
            if (!fits(filaments->values[slot])) review.filaments.push_back(slot);
    return review;
}

} // namespace Slic3r
