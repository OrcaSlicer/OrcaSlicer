#include "SupportMaterialRecommendation.hpp"

#include "Field.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/Support/SupportParameters.hpp"

#include <algorithm>

namespace Slic3r::GUI {

namespace {
enum class PairingOverrideScope { Region, Plate, Modifier };

constexpr const char* modifier_feature_filaments[] = {
    "wall_filament", "sparse_infill_filament", "solid_infill_filament"
};

struct SparseInfillOverride {
    const ConfigOptionPercent* density;
    int filament;
};

// A modifier may cover only part of a region. Keep earlier possibilities and apply
// each override in volume order, as in PrintApply. Classic gap fill is handled separately.
void append_sparse_infill_filaments(const PrintRegionConfig& region,
                                    const std::vector<SparseInfillOverride>& overrides,
                                    std::vector<int>& filaments)
{
    bool can_fill = region.sparse_infill_density.value > 0;
    std::vector<int> dormant;
    (can_fill ? filaments : dormant).push_back(region.sparse_infill_filament.value);

    for (const auto& [density, slot] : overrides) {
        const bool enables_fill = density && density->value > 0;
        if (slot > 0) {
            const bool active = density ? enables_fill : can_fill;
            (active ? filaments : dormant).push_back(slot);
        } else if (enables_fill) {
            // A density-only override can reactivate any earlier slot in the overlap.
            filaments.insert(filaments.end(), dormant.begin(), dormant.end());
            dormant.clear();
        }
        can_fill |= enables_fill;
    }
}

bool has_support_pairing_override(const DynamicPrintConfig& config, PairingOverrideScope scope)
{
    using Effect = ConfigOptionDef::SupportPairingEffect;
    return std::any_of(config.cbegin(), config.cend(), [scope](const auto& option) {
        // These modifier options are checked through the features they can enable.
        if (scope == PairingOverrideScope::Modifier) {
            const auto& key = option.first;
            if (key == "wall_loops" || key == "extruder" || key == "sparse_infill_density" ||
                key == "top_shell_layers" || key == "bottom_shell_layers" ||
                key == "gap_infill_speed" || key == "alternate_extra_wall" ||
                std::any_of(std::begin(modifier_feature_filaments), std::end(modifier_feature_filaments),
                    [&key](const char* slot) { return key == slot; }))
                return false;
        }
        const auto* definition = print_config_def.get(option.first);
        if (definition == nullptr)
            return true;

        switch (definition->support_pairing_effect) {
        case Effect::Independent:
        case Effect::ObjectFlush:   // Checked separately by has_effective_object_flush().
            return false;
        case Effect::FilamentSlot:
            // Region overrides treat zero as inheritance. Plate config replaces the process value.
            return scope == PairingOverrideScope::Plate || option.second->getInt() != 0;
        default:
            return true;
        }
    });
}

bool plate_has_layer_tool_change(const Model& model, int plate_index)
{
    const auto it = model.plates_custom_gcodes.find(plate_index);
    // MultiAsSingle tool changes can replace the object's assigned filament for a layer.
    return it != model.plates_custom_gcodes.end() && it->second.mode == CustomGCode::MultiAsSingle &&
        std::any_of(it->second.gcodes.begin(), it->second.gcodes.end(),
            [](const auto& item) { return item.type == CustomGCode::ToolChange; });
}

bool has_effective_object_flush(const ModelObject& object, const DynamicPrintConfig& process,
    const SupportRecommendationPlates& plates)
{
    static const auto flush_keys = [] {
        t_config_option_keys keys;
        for (const auto& [key, definition] : print_config_def.options)
            if (definition.support_pairing_effect == ConfigOptionDef::SupportPairingEffect::ObjectFlush)
                keys.push_back(key);
        return keys;
    }();

    return std::any_of(flush_keys.begin(), flush_keys.end(), [&](const auto& key) {
        // The object wins even when it explicitly disables flushing on a plate that enables it.
        if (const auto* local = object.config.get().opt<ConfigOptionBool>(key))
            return local->value;
        const auto* process_option = process.opt<ConfigOptionBool>(key);
        const bool process_enabled = process_option && process_option->value;
        if (plates.empty())
            return process_enabled;
        return std::any_of(plates.begin(), plates.end(), [&](const auto& plate) {
            const auto* plate_option = plate.second->template opt<ConfigOptionBool>(key);
            return plate_option ? plate_option->value : process_enabled;
        });
    });
}

bool has_independent_bottom_interface(const PrintObjectConfig& config, const ModelObject& object, double top_gap)
{
    // Organic can land with the base filament and its toolpath ignores independent bottom spacing.
    // Resolve the final style: zero top Z may switch a default tree from Organic to Hybrid.
    return config.support_interface_bottom_layers.value != 0 &&
        resolve_support_style(config.support_style.value, config.support_type.value,
            object.has_custom_layering(), top_gap == 0.) != smsTreeOrganic;
}

void filter_pla_petg_top_gap(DynamicPrintConfig& changes, const PrintObjectConfig& config, const ModelObject& object)
{
    if (!changes.has("support_top_z_distance") || has_independent_bottom_interface(config, object, 0.))
        return;
    // A zero bottom gap inherits the top gap. With no bottom interface, the base filament
    // can touch the model. Only lower the inherited gap if that material is known to be safe
    // or automatic normal support is restricted to the bed with no forced support.
    const bool uses_interface_filament = config.support_interface_filament.value > 0 &&
        config.support_filament.value == config.support_interface_filament.value;
    if (config.support_bottom_z_distance.value > 0. || uses_interface_filament)
        return;
    const bool bed_only = config.support_type.value == stNormalAuto && config.support_on_build_plate_only.value &&
        config.enforce_support_layers.value == 0 && std::none_of(object.volumes.begin(), object.volumes.end(), [](const ModelVolume* volume) {
            return volume == nullptr || volume->is_support_enforcer() || volume->is_fdm_support_painted();
        });
    if (!bed_only)
        changes.erase("support_top_z_distance");
}

void filter_pla_petg_interface_changes(DynamicPrintConfig& changes, const PrintObjectConfig& config,
    const ModelObject& object, double final_top_gap)
{
    if (config.support_ironing.value)
        changes.erase("support_interface_spacing");
    if (!has_independent_bottom_interface(config, object, final_top_gap)) {
        changes.erase("support_bottom_z_distance");
        changes.erase("support_bottom_interface_spacing");
    }
    // Bottom Z = 0 only produces a zero gap if the final top gap is also zero.
    if (final_top_gap != 0.)
        changes.erase("support_bottom_z_distance");
}
}

SupportRecommendation assess_pla_petg_support(int interface_filament,
    const std::vector<ModelObject*>& objects, const DynamicPrintConfig& process,
    const std::vector<std::string>& material_types, size_t total_filaments,
    SupportRecommendationScope scope, const SupportRecommendationPlates& plates)
{
    if (interface_filament < 1 || size_t(interface_filament) > material_types.size())
        return SupportRecommendation::NoMatch;
    const std::string& interface_type = material_types[interface_filament - 1];
    if (interface_type != "PLA" && interface_type != "PETG")
        return SupportRecommendation::NoMatch;
    const char* opposite_type = interface_type == "PETG" ? "PLA" : "PETG";
    if (total_filaments == material_types.size() &&
        std::none_of(material_types.begin(), material_types.end(), [&](const std::string& type) {
            return type.empty() || type == opposite_type;
        }))
        return SupportRecommendation::NoMatch;

    PrintRegionConfig default_region;
    default_region.apply(process, true);
    PrintObjectConfig default_object;
    default_object.apply(process, true);
    bool has_opposite = false;
    bool has_unknown = false;
    bool safe = scope == SupportRecommendationScope::Global ||
        (scope == SupportRecommendationScope::SingleObject && objects.size() == 1);
    if (safe && !objects.empty() && objects.front() != nullptr) {
        const Model& model = *objects.front()->get_model();
        // Plate overrides can introduce another material or shadow values applied at process scope.
        safe = std::all_of(plates.begin(), plates.end(), [&](const auto& plate) {
            return !has_support_pairing_override(*plate.second, PairingOverrideScope::Plate) &&
                !plate_has_layer_tool_change(model, plate.first);
        });
    }
    for (const ModelObject* object : objects) {
        if (object == nullptr) {
            has_unknown = true;
            continue;
        }

        // Support settings are shared by all contacts of this object.
        const auto* object_interface = object->config.get().opt<ConfigOptionInt>("support_interface_filament");
        if (object_interface && object_interface->value != interface_filament)
            safe = false;
        auto effective_option = [&](const char* key) {
            const auto* local = object->config.option(key);
            return local ? local : process.option(key);
        };
        for (const auto& [range, config] : object->layer_config_ranges)
            has_unknown |= has_support_pairing_override(config.get(), PairingOverrideScope::Region);
        safe &= !has_effective_object_flush(*object, process, plates);

        PrintObjectConfig object_config = default_object;
        object_config.apply(object->config.get(), true);
        const BrimType brim_type = object_config.brim_type.value;
        const bool has_brim = object_config.raft_layers.value <= 0 &&
            ((brim_type != btNoBrim && object_config.brim_width.value > 0.) || brim_type == btAutoBrim ||
                (brim_type == btPainted && !object->brim_points.empty()));
        const auto* spiral_mode = effective_option("spiral_mode");
        const bool has_spiral_wall = spiral_mode && spiral_mode->getBool();
        const bool uses_classic_walls = has_spiral_wall || object_config.wall_generator.value == PerimeterGeneratorType::Classic;
        const auto is_model_material = [&](int id) {
            return id > 0 && size_t(id) <= material_types.size() && material_types[id - 1] == opposite_type;
        };
        int modifier_wall_loops = 0;
        bool modifier_can_enable_infill = false;
        std::vector<SparseInfillOverride> sparse_overrides;
        bool modifier_can_enable_shells = false;
        bool modifier_can_enable_gap_fill = false;
        bool modifier_can_enable_extra_wall = false;
        std::vector<int> modifier_filaments[3];
        bool has_explicit_modifier_filament = false;
        for (const ModelVolume* modifier : object->volumes) {
            if (!modifier || !modifier->is_modifier())
                continue;
            const auto& config = modifier->config.get();
            has_unknown |= !modifier->material_id().empty() || modifier->is_mm_painted() ||
                has_support_pairing_override(config, PairingOverrideScope::Modifier);
            if (const auto* loops = config.opt<ConfigOptionInt>("wall_loops"))
                modifier_wall_loops = std::max(modifier_wall_loops, loops->value);
            const auto* density = config.opt<ConfigOptionPercent>("sparse_infill_density");
            const auto* sparse_slot = config.opt<ConfigOptionInt>("sparse_infill_filament");
            modifier_can_enable_infill |= density && density->value > 0;
            if (density || (sparse_slot && sparse_slot->value > 0))
                sparse_overrides.push_back({density, sparse_slot ? sparse_slot->value : 0});
            for (const char* key : {"top_shell_layers", "bottom_shell_layers"})
                if (const auto* layers = config.opt<ConfigOptionInt>(key))
                    modifier_can_enable_shells |= layers->value > 0;
            if (const auto* speed = config.opt<ConfigOptionFloats>("gap_infill_speed"))
                modifier_can_enable_gap_fill |= !speed->values.empty() && speed->values.front() > 0.;
            if (const auto* extra_wall = config.opt<ConfigOptionBool>("alternate_extra_wall"))
                modifier_can_enable_extra_wall |= extra_wall->value;
            for (size_t feature = 0; feature < std::size(modifier_feature_filaments); ++feature) {
                if (const auto* slot = config.opt<ConfigOptionInt>(modifier_feature_filaments[feature]);
                    slot && slot->value != 0) {
                    const int id = slot->value;
                    if (id < 1 || size_t(id) > material_types.size() || material_types[id - 1].empty())
                        has_unknown = true;
                    else
                        modifier_filaments[feature].push_back(id);
                }
            }
            const auto* slot = config.opt<ConfigOptionInt>("extruder");
            if (slot && slot->value != 0) {
                has_explicit_modifier_filament = true;
                has_unknown |= !is_model_material(slot->value);
            }
        }
        bool has_model_part = false;
        for (const ModelVolume* volume : object->volumes) {
            if (volume == nullptr) {
                has_unknown = true;
                continue;
            }

            if (!volume->is_model_part())
                continue;

            has_model_part = true;
            auto filaments = volume->get_extruders();
            if (filaments.empty())
                has_unknown = true;
            const auto region = region_config_from_model_volume(default_region, nullptr, *volume, total_filaments);
            // Different physical slots can contain the same model material.
            if (has_explicit_modifier_filament && !is_model_material(std::max(1, volume->extruder_id())))
                has_unknown = true;
            // Without intersection data, any part can gain walls or classic gap fill.
            const int wall_loops = std::max(region.wall_loops.value, modifier_wall_loops);
            // An intersecting modifier can activate infill even if the part has zero density.
            const bool has_sparse_infill = region.sparse_infill_density.value > 0 || modifier_can_enable_infill;
            const bool has_walls = wall_loops > 0 || has_brim || has_spiral_wall || region.only_one_wall_first_layer.value ||
                ((region.alternate_extra_wall.value || modifier_can_enable_extra_wall) && has_sparse_infill);
            // Classic can gap-fill between existing walls even at zero sparse density.
            const auto& gap_speeds = region.gap_infill_speed.values;
            const bool has_wall_gap_fill = uses_classic_walls && wall_loops > 1 &&
                (modifier_can_enable_gap_fill || (!gap_speeds.empty() && gap_speeds.front() > 0.));
            // Sparse infill can be promoted to solid infill even with both shells disabled.
            const bool has_solid_infill = region.top_shell_layers.value > 0 || region.bottom_shell_layers.value > 0 ||
                has_sparse_infill || modifier_can_enable_shells || !region.extra_solid_infills.value.empty() ||
                region.ironing_type.value == IroningType::AllSolid;
            // Classic gap fill can use a sparse slot at zero density. Keep all candidates
            // in that case, otherwise pair sparse slots with the density that can activate them.
            if (has_sparse_infill && !has_wall_gap_fill)
                append_sparse_infill_filaments(region, sparse_overrides, filaments);
            const bool feature_enabled[] = {has_walls, has_wall_gap_fill, has_solid_infill};
            const int inherited_filaments[] = {
                region.wall_filament.value, region.sparse_infill_filament.value, region.solid_infill_filament.value
            };
            for (size_t feature = 0; feature < std::size(feature_enabled); ++feature) {
                if (!feature_enabled[feature])
                    continue;
                filaments.push_back(inherited_filaments[feature]);
                const auto& overrides = modifier_filaments[feature];
                filaments.insert(filaments.end(), overrides.begin(), overrides.end());
            }
            // Virtual slots may switch physical materials by layer.
            for (int id : filaments) {
                if (id < 1 || size_t(id) > material_types.size() || material_types[id - 1].empty()) {
                    has_unknown = true;
                    continue;
                }
                const bool matches = is_model_material(id);
                has_opposite |= matches;
                safe &= matches;
            }
        }
        has_unknown |= !has_model_part;
    }

    if (has_unknown)
        return SupportRecommendation::Advice;
    if (!has_opposite)
        return SupportRecommendation::NoMatch;
    return safe ? SupportRecommendation::Automatic : SupportRecommendation::Advice;
}

DynamicPrintConfig support_recommendation_changes(bool dedicated_support, const DynamicPrintConfig& current)
{
    DynamicPrintConfig recommended;
    recommended.set_key_value("support_top_z_distance", new ConfigOptionFloat(0));
    recommended.set_key_value("support_interface_spacing", new ConfigOptionFloat(0));
    recommended.set_key_value("support_interface_pattern",
        new ConfigOptionEnum<SupportMaterialInterfacePattern>(smipRectilinearInterlaced));
    if (dedicated_support) {
        recommended.set_key_value("independent_support_layer_height", new ConfigOptionBool(false));
    } else {
        recommended.set_key_value("support_bottom_z_distance", new ConfigOptionFloat(0));
        recommended.set_key_value("support_bottom_interface_spacing", new ConfigOptionFloat(0));
        recommended.set_key_value("support_base_pattern", new ConfigOptionEnum<SupportMaterialPattern>(smpDefault));
        recommended.set_key_value("support_interface_top_layers", new ConfigOptionInt(3));
    }

    DynamicPrintConfig changes;
    for (const auto& key : current.diff(recommended))
        changes.set_key_value(key, recommended.option(key)->clone());
    return changes;
}

DynamicPrintConfig pla_petg_global_support_changes(const DynamicPrintConfig& process,
    const std::vector<ModelObject*>& objects)
{
    DynamicPrintConfig changes = support_recommendation_changes(false, process);
    for (const auto& key : changes.keys()) {
        const ConfigOption& target = *changes.option(key);
        bool inherited = false;
        const bool reaches_target = std::all_of(objects.begin(), objects.end(), [&](const ModelObject* object) {
            const ConfigOption* local = object->config.option(key);
            inherited |= local == nullptr;
            return local == nullptr || *local == target;
        });
        // Global edits preserve explicit object values. Require an inheriting object and
        // the recommended result throughout the affected scope for every advertised change.
        if (!inherited || !reaches_target)
            changes.erase(key);
    }
    PrintObjectConfig defaults;
    defaults.apply(process, true);
    std::vector<PrintObjectConfig> effective_objects;
    effective_objects.reserve(objects.size());
    for (const ModelObject* object : objects) {
        auto& current = effective_objects.emplace_back(defaults);
        current.apply(object->config.get(), true);
        filter_pla_petg_top_gap(changes, current, *object);
    }
    const auto effective = [&](const ModelObject* object, const char* key) {
        if (const auto* local = object->config.option(key))
            return local;
        const auto* updated = changes.option(key);
        return updated ? updated : process.option(key);
    };
    // Filtering a shadowed layer-count change can leave other objects without an interface.
    // Verify the final state before offering a zero-gap configuration.
    if (std::any_of(objects.begin(), objects.end(), [&](const ModelObject* object) {
            const auto* layers = effective(object, "support_interface_top_layers");
            return layers == nullptr || layers->getInt() <= 0;
        }))
        return {};
    for (size_t i = 0; i < objects.size(); ++i) {
        const auto& current = effective_objects[i];
        const auto* top = effective(objects[i], "support_top_z_distance");
        filter_pla_petg_interface_changes(changes, current, *objects[i], top ? top->getFloat() : current.support_top_z_distance.value);
    }
    return changes;
}

DynamicPrintConfig pla_petg_object_support_changes(const DynamicPrintConfig& process, const ModelObject& object)
{
    DynamicPrintConfig effective = process;
    effective.apply(object.config.get());
    auto changes = support_recommendation_changes(false, effective);
    PrintObjectConfig current;
    current.apply(effective, true);
    filter_pla_petg_top_gap(changes, current, object);
    const double final_top_gap = changes.has("support_top_z_distance") ? 0. : current.support_top_z_distance.value;
    filter_pla_petg_interface_changes(changes, current, object, final_top_gap);
    return changes;
}

void apply_pla_petg_support_object_settings(const SupportRecommendationObjectChanges& changes)
{
    // An explicit recommendation may equal the process value while replacing a different local value.
    // Write each patch directly so the preset-relative reload cannot discard an explicit zero.
    for (const auto& [object, patch] : changes)
        object->config.apply(patch);
}

wxString format_support_recommendation_distance(double value)
{
    const wxString formatted = double_to_string(value);
    if (value != 0 && formatted == "0")
        return wxString::FromUTF8(ConfigOptionFloat(value).serialize());
    return formatted;
}

}
