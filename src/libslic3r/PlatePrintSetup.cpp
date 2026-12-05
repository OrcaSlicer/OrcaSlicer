#include "PlatePrintSetup.hpp"
#include "PresetBundle.hpp"
#include "Config.hpp"
#include "Exception.hpp"
#include "Preset.hpp"
#include "DiscoveredPrinter.hpp"
#include "BoundingBox.hpp"
#include "BrimEarsPoint.hpp"
#include "I18N.hpp"
#include "Model.hpp"
#include "PlateLayout.hpp"
#include "Point.hpp"
#include "PrintConfig.hpp"
#include <boost/log/trivial.hpp>
#include <Eigen/Core>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <map>
#include <optional>
#include <utility>
#include <algorithm>
#include <array>
#include <cmath>
#include <set>

namespace Slic3r {

Vec2d workspace_plate_stride(double width, double depth)
{
    return {std::max({width * 1.2, width + workspace_controls_clearance, 204.}),
            depth + std::max(depth * .2, workspace_title_clearance)};
}

Vec2d orca_plate_origin(int index, int count, double width, double depth)
{
    // PartPlateList::m_plate_width/m_plate_depth and the 3MF exporter use whole
    // millimetres. Matching them keeps fractional beds on the file's grid.
    width = std::trunc(width);
    depth = std::trunc(depth);
    const int columns = std::max(1, int(std::ceil(std::sqrt(double(count)))));
    return {index % columns * (width * 1.2), -(index / columns) * (depth * 1.2)};
}

namespace {
bool local_connection_setting(const std::string& key)
{
    static constexpr std::array<const char*, 8> keys {
        "print_host", "print_host_webui", "printhost_apikey", "printhost_cafile",
        "printhost_user", "printhost_password", "printhost_port", "enable_filament_dynamic_map"
    };
    return std::find(keys.begin(), keys.end(), key) != keys.end();
}

[[noreturn]] void unrestorable_plate_setting(const std::string& key)
{
    BOOST_LOG_TRIVIAL(error) << "Cannot restore plate setting " << key;
    throw RuntimeError(_u8L("This plate's printing setup can't be restored by this version of Porca."));
}
}

void PlatePrintSetup::capture(const PresetBundle& bundle)
{
    config = bundle.full_config_secure();
    // Live routing must be refreshed from the destination, not replayed from a file.
    config.erase("enable_filament_dynamic_map");
}

void PlatePrintSetup::activate(PresetBundle& bundle, const std::string& plate_name) const
{
    if (empty())
        throw RuntimeError("The plate has no printing setup.");
    bundle.load_config_model(plate_name, config);
}

PlateModelState plate_model_state(const Model& model, const std::set<std::pair<int, int>>& instances)
{
    PlateModelState state;
    const auto add = [&state](auto value) {
        static_assert(sizeof(value) <= sizeof(std::uint64_t));
        std::uint64_t word = 0;
        std::memcpy(&word, &value, sizeof(value));
        state.push_back(word);
    };
    const auto add_matrix = [&add](const Transform3d& transform) {
        for (Eigen::Index i = 0; i < transform.matrix().size(); ++i) add(transform.matrix().data()[i]);
    };
    // ModelConfigObject keeps its own timestamp() private; ModelConfig's is the same stamp.
    const auto stamp = [](const ModelConfig& config) { return config.timestamp(); };
    std::set<const ModelObject*> described;
    for (const auto& [object_index, instance_index] : instances) {
        if (object_index < 0 || size_t(object_index) >= model.objects.size()) continue;
        const ModelObject& object = *model.objects[size_t(object_index)];
        if (instance_index < 0 || size_t(instance_index) >= object.instances.size()) continue;
        const ModelInstance& instance = *object.instances[size_t(instance_index)];
        add(object.id().id);
        add(instance.id().id);
        add(instance.printable);
        add_matrix(instance.get_transformation().get_matrix());
        if (!described.insert(&object).second) continue;
        add(object.printable);
        add(stamp(object.config));
        add(object.layer_height_profile.timestamp());
        for (int axis = 0; axis < 3; ++axis) add(object.origin_translation[axis]);
        add(object.layer_config_ranges.size());
        for (const auto& [range, config] : object.layer_config_ranges) {
            add(range.first);
            add(range.second);
            add(stamp(config));
        }
        add(object.brim_points.size());
        for (const BrimPoint& point : object.brim_points) {
            for (int axis = 0; axis < 3; ++axis) add(point.pos[axis]);
            add(point.head_front_radius);
        }
        // A replaced mesh gives its part a new identity.
        add(object.volumes.size());
        for (const ModelVolume* volume : object.volumes) {
            add(volume->id().id);
            add(int(volume->type()));
            add_matrix(volume->get_matrix());
            add(stamp(volume->config));
            for (const FacetsAnnotation* paint : {&volume->supported_facets, &volume->seam_facets, &volume->mmu_segmentation_facets,
                                                  &volume->fuzzy_skin_facets})
                add(paint->timestamp());
        }
    }
    return state;
}

void PlateSliceSources::record(int print, int plate, const DynamicPrintConfig& setup, const DynamicPrintConfig& options,
                               PlateModelState objects)
{
    m_sources[print] = {plate, setup, options, std::move(objects)};
}

const DynamicPrintConfig* PlateSliceSources::shared() const
{
    if (!m_shared_config && m_shared) m_shared_config = m_shared();
    return m_shared_config ? &*m_shared_config : nullptr;
}

bool PlateSliceSources::keeps(int print, int plate, const DynamicPrintConfig& setup, const DynamicPrintConfig& options,
                              const PlateModelState& objects) const
{
    // A Print that held no valid result before the jump has nothing to keep.
    const auto found = m_sources.find(print);
    if (found == m_sources.end()) return false;
    const Source& sliced = found->second;
    if (sliced.objects != objects || sliced.options != options) return false;
    if (sliced.setup.empty() && setup.empty()) return true;
    const DynamicPrintConfig* before = sliced.setup.empty() ? shared() : &sliced.setup;
    const DynamicPrintConfig* after = setup.empty() ? shared() : &setup;
    if (!before || !after || !same_plate_layout_settings(*before, *after)) return false;
    return plate_tower_position(*before, sliced.plate) == plate_tower_position(*after, plate);
}

namespace {
constexpr std::array<const char*, 2> tower_keys {"wipe_tower_x", "wipe_tower_y"};
}

std::optional<Vec2d> plate_tower_position(const DynamicPrintConfig& config, int index)
{
    const auto* x = config.option<ConfigOptionFloats>(tower_keys[0]);
    const auto* y = config.option<ConfigOptionFloats>(tower_keys[1]);
    if (!x || !y || x->values.empty() || y->values.empty() || index < 0) return std::nullopt;
    // As Print reads it: an index past the end reads the first entry.
    return Vec2d(x->get_at(size_t(index)), y->get_at(size_t(index)));
}

void set_plate_tower_position(DynamicPrintConfig& config, const Vec2d& position)
{
    for (int axis = 0; axis < 2; ++axis)
        if (auto* values = config.option<ConfigOptionFloats>(tower_keys[axis])) values->values = {position[axis]};
}

void keep_plate_tower_position(DynamicPrintConfig& config, int index)
{
    if (const auto position = plate_tower_position(config, index)) set_plate_tower_position(config, *position);
}

void set_plate_tower_positions(DynamicPrintConfig& config, const std::vector<std::optional<Vec2d>>& positions)
{
    if (positions.empty()) return;
    for (int axis = 0; axis < 2; ++axis) {
        auto* option = config.option<ConfigOptionFloats>(tower_keys[axis]);
        if (!option || option->values.empty()) continue;
        std::vector<double> values(positions.size());
        for (size_t i = 0; i < positions.size(); ++i)
            values[i] = positions[i] ? (*positions[i])[axis] : option->get_at(i);
        option->values = std::move(values);
    }
}

const std::vector<std::string>& plate_process_edit_keys()
{
    static const std::vector<std::string> keys = [] {
        std::vector<std::string> result;
        for (const auto& key : Preset::print_options()) {
            const auto* def = print_config_def.get(key);
            // Slot numbers and tool variants have different meanings on different
            // printers. Text, lists, scripts and plugin controls stay plate-local.
            if (!def || def->label.empty() || def->category.empty() || def->is_code || def->readonly ||
                key.find("filament") != std::string::npos || key.find("extruder") != std::string::npos)
                continue;
            if (key == "enable_wrapping_detection" || key == "wipe_tower_wall_type" ||
                key == "enable_mixed_color_sublayer" || key == "timelapse_type")
                continue; // These require printer capability or palette-specific UI.
            switch (def->type) {
            case coBool: case coInt: case coFloat: case coPercent: case coFloatOrPercent: case coEnum:
                result.push_back(key);
                break;
            default: break;
            }
        }
        return result;
    }();
    return keys;
}


namespace {
bool plate_process_edit_key(const std::string& key)
{
    static const std::set<std::string> keys(plate_process_edit_keys().begin(), plate_process_edit_keys().end());
    return keys.count(key) > 0;
}

nlohmann::json process_config_json(const DynamicPrintConfig& config)
{
    auto result = nlohmann::json::object();
    for (const auto& key : config.keys()) {
        const auto* option = config.option(key);
        if (!plate_process_edit_key(key)) {
            BOOST_LOG_TRIVIAL(error) << "Project or stage print settings contain unsupported key " << key;
            throw RuntimeError(_u8L("Some of this project's print settings can't be saved."));
        }
        result[key] = {{"value", option->serialize()}};
        if (option->type() == coFloat || option->type() == coPercent || option->type() == coFloatOrPercent)
            result[key]["number"] = option->getFloat();
    }
    return result;
}
[[noreturn]] void unsupported_process_setting(const std::string& key)
{
    BOOST_LOG_TRIVIAL(error) << "Cannot restore project or stage print setting " << key;
    throw RuntimeError(_u8L("This project's print settings can't be restored by this version of Porca."));
}

DynamicPrintConfig process_config_from_json(const nlohmann::json& values)
{
    if (!values.is_object()) unsupported_process_setting("(not an object)");
    DynamicPrintConfig result;
    for (const auto& item : values.items()) {
        if (!plate_process_edit_key(item.key())) unsupported_process_setting(item.key());
        const auto& entry = item.value();
        if (!entry.is_object() || !entry.contains("value") || !entry.at("value").is_string() ||
            (entry.contains("number") && !entry.at("number").is_number()))
            unsupported_process_setting(item.key());
        result.set_deserialize_strict({{item.key(), entry.at("value").get<std::string>()}});
        auto* option = result.option(item.key());
        if (entry.contains("number")) {
            const double number = entry.at("number").get<double>();
            if (!std::isfinite(number)) unsupported_process_setting(item.key());
            if (option->type() == coFloatOrPercent) static_cast<ConfigOptionFloatOrPercent*>(option)->value = number;
            else if (option->type() == coFloat || option->type() == coPercent) static_cast<ConfigOptionFloat*>(option)->value = number;
            else unsupported_process_setting(item.key());
        }
    }
    return result;
}

// Every setting read by the non-interactive dependency checks below.
constexpr const char* process_edit_dependency_keys[] = {
    "ironing_spacing", "support_ironing_spacing", "xy_hole_compensation", "xy_contour_compensation",
    "elefant_foot_compensation", "spiral_mode", "detect_thin_wall", "overhang_reverse", "timelapse_type",
    "enable_wrapping_detection", "alternate_extra_wall", "ensure_vertical_shell_thickness", "enable_support",
    "detect_overhang_wall", "support_style", "support_type", "seam_slope_type", "seam_slope_start_height",
    "layer_height", "initial_layer_print_height", "infill_lock_depth", "skin_infill_depth", "fuzzy_skin_mode",
    "wall_generator", "belt_printer", "raft_layers", "draft_shield", "brim_type"
};
}

std::string ProcessSettingsScopes::serialize() const
{
    auto stage_values = nlohmann::json::object();
    for (const auto& [stage, config] : stages) stage_values[stage] = process_config_json(config);
    auto shared_values = nlohmann::json::object();
    for (const auto& [id, setup] : shared) {
        if (id.empty() || setup.name.empty()) unsupported_process_setting("shared setup name");
        shared_values[id] = {{"name", setup.name}, {"printer", setup.printer}, {"nozzles", setup.nozzles},
                             {"preset", setup.preset}, {"settings", process_config_json(setup.settings)}};
    }
    return nlohmann::json{{"version", shared.empty() ? 1 : 2}, {"project", process_config_json(project)},
                          {"stages", stage_values}, {"shared", shared_values}}.dump();
}
ProcessSettingsScopes ProcessSettingsScopes::deserialize(const std::string& value)
{
    if (value.empty()) return {};
    const auto data = nlohmann::json::parse(value);
    if ((data.at("version") != 1 && data.at("version") != 2) || !data.at("stages").is_object() || data.at("stages").size() > 256)
        throw RuntimeError(_u8L("This project's print settings require a newer version of Porca."));
    ProcessSettingsScopes result;
    result.project = process_config_from_json(data.at("project"));
    for (const auto& item : data.at("stages").items()) result.stages[item.key()] = process_config_from_json(item.value());
    if (data.at("version") == 2) {
        const auto& shared = data.at("shared");
        if (!shared.is_object() || shared.size() > 256) unsupported_process_setting("shared setups");
        for (const auto& item : shared.items()) {
            const auto& entry = item.value();
            SharedProcessSetup setup{entry.at("name").get<std::string>(), entry.at("printer").get<std::string>(),
                                     entry.at("nozzles").get<std::string>(), entry.at("preset").get<std::string>(),
                                     process_config_from_json(entry.at("settings"))};
            if (item.key().empty() || setup.name.empty()) unsupported_process_setting("shared setup name");
            result.shared.emplace(item.key(), std::move(setup));
        }
    }
    return result;
}

PlateProcessEdit prepare_plate_process_edit(const DynamicPrintConfig& config,
                                          const DynamicPrintConfig& overrides,
                                          const DynamicPrintConfig& changes)
{
    PlateProcessEdit result;
    result.config = config;
    result.overrides = overrides;
    for (const auto& key : changes.keys()) {
        const auto* value = changes.option(key);
        const auto* original = config.option(key);
        if (!plate_process_edit_key(key) || !original || original->type() != value->type()) {
            result.errors.emplace(key, L("Change this setting on each plate."));
            continue;
        }
        result.config.set_key_value(key, value->clone());
        if (overrides.has(key)) result.overrides.set_key_value(key, value->clone());
    }
    if (!result.errors.empty()) return result;
    DynamicPrintConfig effective = result.config;
    effective.apply(result.overrides);
    // The checks below read these settings directly. A partial plate config
    // cannot be checked, so report it rather than dereferencing a missing option.
    for (const char* key : process_edit_dependency_keys) {
        const auto* option = effective.option(key);
        const auto* def = print_config_def.get(key);
        if (!option || !def || option->type() != def->type)
            result.errors[key] = L("Choose compatible print settings for this plate before applying.");
    }
    if (!result.errors.empty()) return result;
    // CLI validation reports dependent settings instead of silently correcting
    // them in a GUI prompt (for example, vase mode's walls, infill and supports).
    result.errors = effective.validate(true);
    if (!result.errors.empty()) {
        DynamicPrintConfig previous = config;
        previous.apply(overrides);
        const auto previous_errors = previous.validate(true);
        // Printer/material profiles can already fail generic validation. An
        // unrelated process edit must not force repairs to those values. Keep
        // newly introduced errors and always validate a field being edited,
        // even when its error text is unchanged.
        for (auto it = result.errors.begin(); it != result.errors.end();) {
            const auto old = previous_errors.find(it->first);
            if (!changes.has(it->first) && old != previous_errors.end() && old->second == it->second)
                it = result.errors.erase(it);
            else
                ++it;
        }
    }
    // These are the non-interactive counterpart of the dependency corrections in
    // ConfigManipulation::update_print_fff_config. Bulk edits must report the
    // conflict; opening a plate later must not silently change a reviewed value.
    auto conflict = [&](const char* key) {
        result.errors[key] = L("Choose compatible print settings for this plate before applying.");
    };
    for (const char* key : {"ironing_spacing", "support_ironing_spacing"})
        if (effective.opt_float(key) < IRONING_SPACING_MIN) conflict(key);
    for (const char* key : {"xy_hole_compensation", "xy_contour_compensation"})
        if (std::abs(effective.opt_float(key)) > 2.) conflict(key);
    if (effective.opt_float("elefant_foot_compensation") > 1.) conflict("elefant_foot_compensation");
    if (effective.opt_bool("spiral_mode") && (effective.opt_bool("detect_thin_wall") ||
        effective.opt_bool("overhang_reverse") || effective.opt_enum<TimelapseType>("timelapse_type") != tlTraditional ||
        effective.opt_bool("enable_wrapping_detection"))) conflict("spiral_mode");
    if (effective.opt_bool("alternate_extra_wall") &&
        effective.opt_enum<EnsureVerticalShellThickness>("ensure_vertical_shell_thickness") == evstAll)
        conflict("alternate_extra_wall");
    if (effective.opt_bool("enable_support")) {
        if (!effective.opt_bool("detect_overhang_wall")) conflict("detect_overhang_wall");
        const auto style = effective.opt_enum<SupportMaterialStyle>("support_style");
        const bool tree = is_tree(effective.opt_enum<SupportType>("support_type"));
        if (tree ? !(style == smsDefault || style == smsTreeSlim || style == smsTreeStrong || style == smsTreeHybrid || style == smsTreeOrganic) :
                   !(style == smsDefault || style == smsGrid || style == smsSnug)) conflict("support_style");
    }
    if (effective.opt_enum<SeamScarfType>("seam_slope_type") != SeamScarfType::None &&
        effective.get_abs_value("seam_slope_start_height") >= effective.opt_float("layer_height"))
        conflict("seam_slope_start_height");
    if (effective.opt_float("infill_lock_depth") > effective.opt_float("skin_infill_depth")) conflict("infill_lock_depth");
    if (effective.opt_enum<FuzzySkinMode>("fuzzy_skin_mode") != FuzzySkinMode::Displacement &&
        effective.opt_enum<PerimeterGeneratorType>("wall_generator") != PerimeterGeneratorType::Arachne)
        conflict("fuzzy_skin_mode");
    if (effective.opt_bool("belt_printer")) {
        if (effective.opt_int("raft_layers") > 0) conflict("raft_layers");
        if (effective.opt_enum<DraftShield>("draft_shield") != dsDisabled) conflict("draft_shield");
    } else if (effective.opt_enum<BrimType>("brim_type") == btLeadingEdgeOnly) conflict("brim_type");
    for (const char* key : {"layer_height", "initial_layer_print_height"}) {
        if (!changes.has(key)) continue;
        const double height = effective.opt_float(key);
        const auto* nozzles = effective.option<ConfigOptionFloats>("nozzle_diameter");
        const auto* minimum = effective.option<ConfigOptionFloats>("min_layer_height");
        const auto* maximum = effective.option<ConfigOptionFloats>("max_layer_height");
        if (!nozzles || nozzles->values.empty()) {
            result.errors[key] = L("Choose a nozzle for this plate first.");
            continue;
        }
        for (size_t i = 0; i < nozzles->values.size(); ++i) {
            const double nozzle = nozzles->values[i];
            const double low = minimum && !minimum->values.empty() ? minimum->get_at(i) : 0.;
            const double high = maximum && !maximum->values.empty() && maximum->get_at(i) > 0. ?
                maximum->get_at(i) : nozzle * 0.75;
            if (!std::isfinite(height) || nozzle <= 0. || height < low - 1e-6 || height > high + 1e-6) {
                result.errors[key] = L("The layer height is outside this printer's nozzle limits.");
                break;
            }
        }
    }
    for (const auto& key : changes.keys()) {
        const auto* value = changes.option(key);
        if (value->type() == coEnum) {
            const auto* def = print_config_def.get(key);
            if (!def->enum_keys_map || std::none_of(def->enum_keys_map->begin(), def->enum_keys_map->end(),
                [&](const auto& entry) { return entry.second == value->getInt(); }))
                result.errors[key] = L("Choose a supported value for this setting.");
        }
        if ((value->type() == coFloat || value->type() == coPercent || value->type() == coFloatOrPercent) &&
            !std::isfinite(value->getFloat()))
            result.errors[key] = L("Enter a finite number.");
        result.changed = result.changed || *config.option(key) != *result.config.option(key) ||
            (overrides.has(key) && *overrides.option(key) != *result.overrides.option(key));
    }
    return result;
}

std::string PlatePrintSetup::serialize(const std::string& process_catalog) const
{
    // GUI import/capture migrates legacy destinations through the local ID map.
    // Reject unmigrated callers too, rather than publishing a connection address.
    if (address_based_printer_destination(destination))
        throw RuntimeError("This printer's project destination must be updated before saving.");
    nlohmann::json values = nlohmann::json::object();
    nlohmann::json exact = nlohmann::json::object();
    for (const auto& key : config.keys()) {
        // Saving must be safe even when a caller supplied a config directly.
        if (local_connection_setting(key)) continue;
        const ConfigOption* option = config.option(key);
        values[key] = option->serialize();
        // Orca's display serialization rounds floats, and some generic enums have
        // no name table. Retain numeric values as well as the readable config.
        switch (option->type()) {
        case coEnum: exact[key] = option->getInt(); break;
        case coEnums: exact[key] = static_cast<const ConfigOptionEnumsGeneric*>(option)->values; break;
        case coFloat:
        case coPercent:
        case coFloatOrPercent: exact[key] = option->getFloat(); break;
        case coFloats:
        case coPercents: exact[key] = static_cast<const ConfigOptionVector<double>*>(option)->values; break;
        case coFloatsOrPercents: {
            exact[key] = nlohmann::json::array();
            for (const auto& value : static_cast<const ConfigOptionVector<FloatOrPercent>*>(option)->values)
                exact[key].push_back(value.value);
            break;
        }
        case coPoints: {
            exact[key] = nlohmann::json::array();
            for (const auto& point : static_cast<const ConfigOptionPoints*>(option)->values)
                exact[key].push_back({point.x(), point.y()});
            break;
        }
        default: break;
        }
    }
    // Version 1 readers ignore every process field, so any of them requires version 2.
    // Version 3 records the plate's source, which version 2 readers would ignore.
    const bool cascade = !process.m_base.empty() || !process.m_overrides.empty() || !process_catalog.empty();
    const bool follows = process.m_source == ProcessSource::Following;
    return nlohmann::json{{"version", !follows ? 3 : cascade ? 2 : 1},
                          {"process_base", process_config_json(process.m_base)}, {"process_overrides", process_config_json(process.m_overrides)},
                          {"independent_process", !follows}, {"shared_process", process.m_shared},
                          {"process_scope_catalog", process_catalog}, {"config", std::move(values)}, {"exact", std::move(exact)},
                          {"destination", destination}, {"destination_name", destination_name}}.dump();
}

PlatePrintSetup PlatePrintSetup::deserialize(const std::string& value, std::string* process_catalog)
{
    const auto data = nlohmann::json::parse(value);
    if ((data.at("version") != 1 && data.at("version") != 2 && data.at("version") != 3) || !data.at("config").is_object())
        throw RuntimeError(_u8L("This plate's printing setup requires a newer version of Porca."));
    PlatePrintSetup setup;
    const auto exact = data.value("exact", nlohmann::json::object());
    if (!exact.is_object()) throw RuntimeError("Cannot restore this plate's printing setup.");
    for (const auto& item : data.at("config").items()) {
        // Project files describe print intent; connection details come from this computer.
        if (local_connection_setting(item.key())) continue;
        ConfigOption* option = setup.config.option(item.key(), true);
        if (!option) unrestorable_plate_setting(item.key());
        const bool numeric_enum = exact.contains(item.key()) && (option->type() == coEnum || option->type() == coEnums);
        if (!numeric_enum && !option->deserialize(item.value().get<std::string>()))
            unrestorable_plate_setting(item.key());
        if (!exact.contains(item.key())) continue;
        const auto& value = exact.at(item.key());
        switch (option->type()) {
        case coEnum: option->setInt(value.get<int>()); break;
        case coEnums: static_cast<ConfigOptionEnumsGeneric*>(option)->values = value.get<std::vector<int>>(); break;
        case coFloat:
        case coPercent:
        case coFloatOrPercent: static_cast<ConfigOptionFloat*>(option)->value = value.get<double>(); break;
        case coFloats:
        case coPercents: {
            // Per-extruder and per-filament vectors keep their readable length. An empty
            // vector is the exception: its readable form is "", which Orca reads as one zero.
            auto& values = static_cast<ConfigOptionVector<double>*>(option)->values;
            if (!value.is_array()) unrestorable_plate_setting(item.key());
            if (value.empty() && item.value().get<std::string>().empty()) values.clear();
            if (values.size() != value.size()) unrestorable_plate_setting(item.key());
            for (size_t i = 0; i < values.size(); ++i) {
                if (!value[i].is_null() && !value[i].is_number()) unrestorable_plate_setting(item.key());
                values[i] = value[i].is_null() ? std::numeric_limits<double>::quiet_NaN() : value[i].get<double>();
            }
            break;
        }
        case coFloatsOrPercents: {
            auto& values = static_cast<ConfigOptionVector<FloatOrPercent>*>(option)->values;
            if (values.size() != value.size()) unrestorable_plate_setting(item.key());
            for (size_t i = 0; i < values.size(); ++i)
                values[i].value = value[i].is_null() ? std::numeric_limits<double>::quiet_NaN() : value[i].get<double>();
            break;
        }
        case coPoints: {
            auto& points = static_cast<ConfigOptionPoints*>(option)->values;
            points.clear();
            for (const auto& point : value) points.emplace_back(point.at(0).get<double>(), point.at(1).get<double>());
            break;
        }
        default: break;
        }
    }
    if (data.at("version") >= 2) {
        setup.process.m_base = process_config_from_json(data.at("process_base"));
        setup.process.m_overrides = process_config_from_json(data.at("process_overrides"));
        const auto catalog = data.value("process_scope_catalog", std::string());
        ProcessSettingsScopes::deserialize(catalog);
        if (process_catalog) *process_catalog = catalog;
    }
    if (data.at("version") == 3) {
        const bool independent = data.at("independent_process").get<bool>();
        setup.process.m_shared = data.at("shared_process").get<std::string>();
        setup.process.m_source = !setup.process.m_shared.empty() ? ProcessSource::Linked :
            independent ? ProcessSource::Independent : ProcessSource::Following;
    }
    setup.destination = data.value("destination", std::string());
    setup.destination_name = data.value("destination_name", std::string());
    // Version 1 inherits Orca's implicit FFF technology when the field is absent.
    for (const char* key : {"printable_area", "printable_height", "nozzle_diameter",
                            "layer_height", "filament_diameter", "filament_type", "filament_colour"})
        if (!setup.config.has(key)) unrestorable_plate_setting(key);
    const auto& area = setup.config.option<ConfigOptionPoints>("printable_area")->values;
    const auto& nozzles = setup.config.option<ConfigOptionFloats>("nozzle_diameter")->values;
    const double height = setup.config.opt_float("printable_height");
    if (Preset::printer_technology(setup.config) != ptFFF || area.size() < 3 ||
        std::any_of(area.begin(), area.end(), [](const Vec2d& point) { return !point.allFinite(); }) ||
        !std::isfinite(height) || height <= 0 || nozzles.empty() ||
        std::any_of(nozzles.begin(), nozzles.end(), [](double nozzle) { return !std::isfinite(nozzle) || nozzle <= 0; }))
        throw RuntimeError("This plate's printing setup is not supported.");
    const auto bed_size = BoundingBoxf(area).size();
    if (bed_size.x() <= 0 || bed_size.y() <= 0 ||
        bed_size.x() > std::numeric_limits<int>::max() || bed_size.y() > std::numeric_limits<int>::max())
        throw RuntimeError("Cannot restore this plate's printable area.");
    return setup;
}

namespace {
bool valid_workspace_frame(const BoundingBoxf& bounds)
{
    return bounds.defined && bounds.min.allFinite() && bounds.max.allFinite() &&
        bounds.min.cwiseAbs().maxCoeff() <= workspace_coordinate_limit &&
        bounds.max.cwiseAbs().maxCoeff() <= workspace_coordinate_limit &&
        bounds.size().minCoeff() >= workspace_stage_min_size;
}
}

bool valid_workspace_stage(const WorkspaceStage& stage)
{
    return !stage.id.empty() && stage.id.size() <= 64 &&
        std::all_of(stage.id.begin(), stage.id.end(), [](unsigned char c) {
            return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                   (c >= '0' && c <= '9') || c == '-';
        }) && !stage.name.empty() && stage.name.size() <= 1024 &&
        stage.name.find_first_not_of(" \t\r\n") != std::string::npos &&
        stage.name.find('\0') == std::string::npos && stage.position.allFinite() &&
        stage.position.cwiseAbs().maxCoeff() <= workspace_coordinate_limit &&
        (!stage.frame.defined || (valid_workspace_frame(stage.frame) &&
            valid_workspace_frame(BoundingBoxf(stage.position + stage.frame.min, stage.position + stage.frame.max))));
}

std::string serialize_workspace_stages(const std::vector<WorkspaceStage>& stages)
{
    if (stages.size() > workspace_stage_capacity) throw RuntimeError("Cannot save this project's stages.");
    auto entries = nlohmann::json::array();
    std::set<std::string> ids;
    bool has_frames = false;
    for (const auto& stage : stages) {
        if (!valid_workspace_stage(stage) || !ids.insert(stage.id).second)
            throw RuntimeError("Cannot save this project's stages.");
        entries.push_back({{"id", stage.id}, {"name", stage.name},
                           {"position", {stage.position.x(), stage.position.y()}}});
        if (stage.frame.defined) {
            entries.back()["frame"] = {{stage.frame.min.x(), stage.frame.min.y()},
                                        {stage.frame.max.x(), stage.frame.max.y()}};
            has_frames = true;
        }
    }
    return nlohmann::json{{"version", has_frames ? 2 : 1}, {"stages", std::move(entries)}}.dump();
}

std::vector<WorkspaceStage> deserialize_workspace_stages(const std::string& value)
{
    const auto data = nlohmann::json::parse(value);
    if (!data.is_object() || !data.at("version").is_number_integer() ||
        (data.at("version") != 1 && data.at("version") != 2))
        throw RuntimeError("This project's stages require a newer version of Porca.");
    const auto& entries = data.at("stages");
    if (!entries.is_array() || entries.size() > workspace_stage_capacity)
        throw RuntimeError("Cannot restore this project's stages.");
    std::vector<WorkspaceStage> stages;
    std::set<std::string> ids;
    for (const auto& entry : entries) {
        const auto& position = entry.at("position");
        if (!position.is_array() || position.size() != 2)
            throw RuntimeError("Cannot restore this project's stages.");
        WorkspaceStage stage{entry.at("id").get<std::string>(), entry.at("name").get<std::string>(),
                             Vec2d(position.at(0).get<double>(), position.at(1).get<double>())};
        if (entry.contains("frame")) {
            const auto& frame = entry.at("frame");
            if (data.at("version") != 2 || !frame.is_array() || frame.size() != 2 ||
                !frame[0].is_array() || frame[0].size() != 2 || !frame[1].is_array() || frame[1].size() != 2)
                throw RuntimeError("Cannot restore this project's stage area.");
            stage.frame = BoundingBoxf(Vec2d(frame[0][0].get<double>(), frame[0][1].get<double>()),
                                      Vec2d(frame[1][0].get<double>(), frame[1][1].get<double>()));
            if (!valid_workspace_frame(stage.frame))
                throw RuntimeError("Cannot restore this project's stage area.");
        }
        if (!valid_workspace_stage(stage) || !ids.insert(stage.id).second)
            throw RuntimeError("Cannot restore this project's stages.");
        stages.push_back(std::move(stage));
    }
    return stages;
}

} // namespace Slic3r
