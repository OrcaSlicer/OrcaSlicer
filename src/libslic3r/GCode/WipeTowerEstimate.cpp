#include "WipeTowerEstimate.hpp"

#include "libslic3r/Polygon.hpp"
#include "PurgeTower.hpp"
#include "WipeTower.hpp"
#include "WipeTower2.hpp"
#include "../ClipperUtils.hpp"
#include "../Config.hpp"
#include "../ExPolygon.hpp"
#include "../Geometry/ConvexHull.hpp"
#include "../Line.hpp"
#include "../FilamentMixer.hpp"
#include "../Point.hpp"
#include "../PrintConfig.hpp"
#include "../libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <utility>
#include <vector>
#include "libslic3r/clonable_ptr.hpp"

namespace Slic3r {

// Every caller today declares all these keys, but the signature accepts any ConfigBase: fall
// back to the key's declared default, never to a hand-copied constant.
static const ConfigOption *option_of(const ConfigBase &config, const char *key)
{
    if (const ConfigOption *opt = config.option(key); opt != nullptr)
        return opt;
    if (const ConfigDef *def = config.def(); def != nullptr)
        if (const ConfigOptionDef *opt_def = def->get(key); opt_def != nullptr)
            return opt_def->default_value.get();
    return nullptr;
}

bool prime_tower_is_printed(const ConfigBase &config, PrintSequence print_sequence, int used_filaments, int num_instances, bool has_mixed_filament)
{
    const auto *ept = config.option<ConfigOptionBool>("enable_prime_tower");
    if (ept == nullptr || !ept->value)
        return false;
    // normalize_fdm_2 only reconsiders the option when the plate uses a filament; below that it
    // leaves the user's choice alone, and there is no tower to reason about either way.
    if (used_filaments <= 0)
        return true;

    const ConfigOption *timelapse = option_of(config, "timelapse_type");
    const bool smooth_timelapse = timelapse != nullptr && timelapse->getInt() == int(TimelapseType::tlSmooth);
    const auto *wrapping = config.option<ConfigOptionBool>("enable_wrapping_detection");
    const bool enable_wrapping = wrapping != nullptr && wrapping->value;
    if (smooth_timelapse || enable_wrapping)
        return true;

    return !((used_filaments == 1 && !has_mixed_filament) || (print_sequence == PrintSequence::ByObject && num_instances > 1));
}

WipeTowerType resolve_wipe_tower_type(const ConfigBase &config)
{
    // printer_model is what the CLI keys its Bambu Lab detection on; the GUI's vendor flag
    // agrees for every shipped profile.
    if (const auto *model = dynamic_cast<const ConfigOptionString *>(config.option("printer_model"));
        model != nullptr && model->value.compare(0, 9, "Bambu Lab") == 0)
        return WipeTowerType::Type1;
    // By value, not by concrete type: a static PrintConfig holds ConfigOptionEnum<T>, a
    // DynamicConfig built from presets holds ConfigOptionEnumGeneric, and both answer getInt().
    const ConfigOption *type = option_of(config, "wipe_tower_type");
    return type != nullptr ? WipeTowerType(type->getInt()) : WipeTowerType::Type2;
}

Polygon estimate_wipe_tower_first_layer_outline(const ConfigBase &config, WipeTowerType tower_type, double width, double depth, double height)
{
    // Type1 ignores the cone option. The wall type is read by value: a preset-shaped config
    // holds it as ConfigOptionEnumGeneric, which a cast to ConfigOptionEnum<T> cannot see.
    const ConfigOption *wall_type  = option_of(config, "wipe_tower_wall_type");
    const ConfigOption *cone_angle = option_of(config, "wipe_tower_cone_angle");
    const bool          cone       = purge_tower(tower_type).supports_cone_wall() && wall_type != nullptr &&
                         wall_type->getInt() == int(WipeTowerWallType::wtwCone) && cone_angle != nullptr;
    return WipeTower2::cone_base_polygon(width, depth, height, cone ? cone_angle->getFloat() : 0.);
}

WipeTowerFootprint estimate_wipe_tower_footprint(const ConfigBase &config, WipeTowerType tower_type, const std::vector<unsigned int> &filament_slots, double layer_height, double max_object_height, double process_height)
{
    WipeTowerFootprint footprint;
    footprint.height = max_object_height;
    // A mixed slot is virtual: the tool ordering resolves it to one of its physical components
    // on every layer. Keep track of mixes in use before expanding them into physical slots.
    std::vector<unsigned int> filament_ids = filament_slots;
    const auto *is_mixed_opt   = dynamic_cast<const ConfigOptionBools *>(option_of(config, "filament_is_mixed"));
    const auto *components_opt = dynamic_cast<const ConfigOptionStrings *>(option_of(config, "filament_mixed_components"));
    const bool uses_mix = is_mixed_opt != nullptr && components_opt != nullptr &&
        std::any_of(filament_slots.begin(), filament_slots.end(), [is_mixed_opt](unsigned int id) {
            return id < is_mixed_opt->values.size() && is_mixed_opt->values[id];
        });
    if (uses_mix)
        filament_ids = expand_mixed_filaments(filament_slots, is_mixed_opt->values, components_opt->values);
    const size_t filaments_cnt = filament_ids.size();
    if (filaments_cnt == 0 || layer_height < EPSILON)
        return footprint;

    auto opt_float = [&config](const char *key) {
        const ConfigOption *opt = option_of(config, key);
        return opt != nullptr ? opt->getFloat() : 0.;
    };
    auto opt_bool = [&config](const char *key) {
        const ConfigOption *opt = option_of(config, key);
        return opt != nullptr && opt->getBool();
    };
    auto opt_enum = [&config](const char *key, int fallback) {
        const ConfigOption *opt = option_of(config, key);
        return opt != nullptr ? opt->getInt() : fallback;
    };
    auto floats_of = [&config](const char *key) { return dynamic_cast<const ConfigOptionFloats *>(option_of(config, key)); };
    auto float_at = [&floats_of](const char *key, unsigned int id, double fallback) {
        const auto *opt = floats_of(key);
        return (opt != nullptr && !opt->values.empty()) ? opt->get_at(id) : fallback;
    };
    auto int_at = [&config](const char *key, unsigned int id, int fallback) {
        const auto *opt = dynamic_cast<const ConfigOptionInts *>(option_of(config, key));
        return (opt != nullptr && !opt->values.empty()) ? opt->get_at(id) : fallback;
    };

    // Both planners size every layer, so the tower has to fit its thinnest one: the first layer
    // when it is printed thinner than the rest.
    if (process_height <= EPSILON)
        process_height = layer_height;
    const double first_layer_height = opt_float("initial_layer_print_height");
    if (first_layer_height > EPSILON)
        layer_height = std::min(layer_height, first_layer_height);

    const bool   type1            = tower_type == WipeTowerType::Type1;
    const double width            = opt_float("prime_tower_width");
    const double prime_volume     = opt_float("prime_volume");
    // Type1 spaces its purge lines by prime_tower_infill_gap, Type2 by wipe_tower_extra_spacing.
    const double extra_spacing    = opt_float(type1 ? "prime_tower_infill_gap" : "wipe_tower_extra_spacing") / 100.;
    const double rib_width        = opt_float("wipe_tower_rib_width");
    const double extra_rib_length = opt_float("wipe_tower_extra_rib_length");
    const auto  *nozzle_opt       = floats_of("nozzle_diameter");
    const double nozzle_diameter  = (nozzle_opt != nullptr && !nozzle_opt->values.empty()) ? nozzle_opt->values.front() : 0.4;
    const bool   dual_nozzle      = nozzle_opt != nullptr && nozzle_opt->values.size() == 2;
    // A hotend rack changes hotends on one toolhead, so nozzle_diameter has one entry there.
    const bool   hotend_rack      = opt_bool("handle_hotend_as_extruder");
    const bool   rib_wall         = opt_enum("wipe_tower_wall_type", int(WipeTowerWallType::wtwRectangle)) == int(WipeTowerWallType::wtwRib);
    const bool   smooth_timelapse = opt_enum("timelapse_type", int(TimelapseType::tlTraditional)) == int(TimelapseType::tlSmooth);
    const bool   wrapping         = opt_bool("enable_wrapping_detection");
    // Reasons a tower is printed with no tool change to purge for: the ones that stop
    // normalize_fdm_2 clearing enable_prime_tower. Its mixed-filament case is not modelled.
    const bool   need_wipe_tower  = smooth_timelapse || wrapping;

    // Fewer than two filaments cannot make a tool change, so only wrapping detection or smooth
    // timelapse print a tower then. The flush volume is no proof of one: it is read from the
    // matrix of every configured slot, nonzero even when a single one of them is used.
    if (filaments_cnt < 2 && !need_wipe_tower)
        return footprint;

    std::pair<float, float> regions{};
    const auto *heights = floats_of("extruder_layer_height");
    if (!type1 && filaments_cnt > 1 && !opt_bool("single_extruder_multi_material") && heights &&
        std::any_of(heights->values.begin(), heights->values.end(), [](double h) { return h > 0.; })) {
        if (const auto *resolved = dynamic_cast<const PrintConfig *>(&config)) {
            regions = WipeTower2::estimate_tool_regions(*resolved, filament_ids, process_height, max_object_height);
        } else {
            // Placement may still have multiple variant rows per filament. Select the
            // same ramming settings as Print::apply before indexing them by filament.
            PrintConfig printer;
            printer.apply(config, true);
            if (const auto *full = dynamic_cast<const DynamicPrintConfig *>(&config); full && full->has_multi_variant_filament()) {
                DynamicPrintConfig variants;
                std::set<std::string> keys{"filament_multitool_ramming", "filament_multitool_ramming_volume", "filament_multitool_ramming_flow"};
                variants.apply_only(config, {"filament_map", "filament_volume_map", "extruder_type", "nozzle_volume_type",
                                             "filament_self_index", "filament_extruder_variant"}, true);
                const t_config_option_keys settings(keys.begin(), keys.end());
                variants.apply_only(config, settings, true);
                normalize_filament_values_to_variants(variants);
                int extruders = 1;
                full->support_different_extruders(extruders);
                std::vector<std::vector<NozzleVolumeType>> volumes;
                const int slots = full->get_extruder_nozzle_volume_count(extruders, volumes);
                variants.update_values_to_printer_extruders_for_multiple_filaments(
                    variants, extruders, slots, keys, "filament_self_index", "filament_extruder_variant");
                printer.apply_only(variants, settings, true);
            }
            regions = WipeTower2::estimate_tool_regions(printer, filament_ids, process_height, max_object_height);
        }
    }

    // A tower printed for one of the reasons above has no tool change to purge for; both
    // planners give it the idle depth below and nothing more.
    // Ordered mixed sublayers can force a change back to the first component on the next
    // layer, just like cyclic ordering (ToolOrdering::enforce_mixed_component_order).
    const bool   change_to_first = WipeTower2::is_cyclic_order(config) || (type1 && uses_mix && opt_bool("enable_mixed_color_sublayer"));
    const size_t purge_count     = filaments_cnt > 1 ? (dual_nozzle || change_to_first ? filaments_cnt : filaments_cnt - 1) : 0;

    // Type2 purges one volume per tool change, at least the filament's minimal purge, and nothing
    // for the filament change length: only Type1 purges that, and Type1 sizes itself from the
    // per-filament plan below.
    double minimal_purge = 0.;
    for (const unsigned int id : filament_ids)
        minimal_purge = std::max(minimal_purge, float_at("filament_minimal_purge_on_wipe_tower", id, 0.));
    const bool         semm = opt_bool("single_extruder_multi_material");
    std::vector<float> wipe_volumes;
    // Single-extruder multi-material purges the flush matrix instead of the prime volume.
    if (!type1 && purge_count > 0 && opt_bool("purge_in_prime_tower") && semm)
        wipe_volumes = WipeTower2::estimate_semm_flush_volumes(config, filament_ids);
    wipe_volumes.resize(purge_count, wipe_volumes.empty() ? float(prime_volume) : *std::max_element(wipe_volumes.begin(), wipe_volumes.end()));

    // The leaving filament is rammed first, as WipeTower2::set_extruder() reads it. Which filament a layer
    // ends on is not known, so leave out the one that rams the least.
    std::vector<WipeTower2::Ramming> rammings;
    if (!type1 && purge_count > 0) {
        const auto *parameters = dynamic_cast<const ConfigOptionStrings *>(option_of(config, "filament_ramming_parameters"));
        const auto *multitool  = dynamic_cast<const ConfigOptionBools *>(option_of(config, "filament_multitool_ramming"));
        const bool  gap_wall   = opt_bool("prime_tower_skip_points") && opt_enum("wipe_tower_wall_type", int(WipeTowerWallType::wtwRectangle)) != int(WipeTowerWallType::wtwCone);
        for (const unsigned int id : filament_ids) {
            WipeTower2::Ramming ramming;
            if (semm && parameters != nullptr && !parameters->values.empty()) {
                ramming.enabled = opt_bool("enable_filament_ramming");
                std::istringstream stream{parameters->get_at(id)};
                stream >> ramming.line_width_ratio >> ramming.step_ratio;
                ramming.line_width_ratio /= 100.f;
                ramming.step_ratio /= 100.f;
                for (float speed = 0.f; stream >> speed;)
                    ramming.volume += 0.25f * speed;
            } else if (!semm && multitool != nullptr && !multitool->values.empty()) {
                ramming.volume           = float(float_at("filament_multitool_ramming_volume", id, 0.));
                ramming.enabled          = multitool->get_at(id) && ramming.volume > 0.f && float_at("filament_multitool_ramming_flow", id, 0.) > 0.;
                ramming.line_width_ratio = 2.f;
                ramming.wipe_on_new_row  = gap_wall;
            }
            rammings.push_back(ramming.enabled ? ramming : WipeTower2::Ramming());
        }
        std::stable_sort(rammings.begin(), rammings.end(), [](const WipeTower2::Ramming &a, const WipeTower2::Ramming &b) { return a.volume > b.volume; });
    }
    std::vector<WipeTower2::ToolChangePlan> tool_changes;
    for (size_t i = 0; i < rammings.size() && i < purge_count; ++i)
        tool_changes.push_back({rammings[i], std::max(wipe_volumes[i], float(minimal_purge))});

    const float extra_flow  = float(opt_float("wipe_tower_extra_flow") / 100.);
    auto        type2_depth = [&](double tower_width) {
        return WipeTower2::estimate_tower_depth(tool_changes, float(tower_width), float(layer_height), float(nozzle_diameter), extra_flow, float(extra_spacing));
    };

    // The Type1 planner wipes each filament's own prime volume after changing to it, in a block
    // per adhesiveness category. The tool order groups filaments by nozzle, so two nozzles
    // cross once (the longer ram) or twice (one ram per nozzle). On a hotend rack the hotends
    // are not known before slicing, so every filament counts as its own hotend, as in Bambu Studio's
    // plate estimate.
    std::vector<WipeTower::PurgeEstimate> purges;
    if (type1 && filaments_cnt > 1) {
        const bool saving_mode   = opt_enum("prime_volume_mode", int(PrimeVolumeMode::pvmDefault)) == int(PrimeVolumeMode::pvmSaving);
        auto       change_length = [&](size_t i) { return float(float_at("filament_change_length", filament_ids[i], 0.)); };
        std::map<int, size_t> longest_by_nozzle;
        for (size_t i = 0; i < filaments_cnt; ++i) {
            const unsigned int       id = filament_ids[i];
            WipeTower::PurgeEstimate purge;
            purge.prime_volume      = saving_mode ? 15.f : float(float_at("filament_prime_volume", id, prime_volume));
            purge.category          = int_at("filament_adhesiveness_category", id, 0);
            purge.filament_diameter = float(float_at("filament_diameter", id, 1.75));
            if (dual_nozzle) {
                auto [it, inserted] = longest_by_nozzle.try_emplace(int_at("filament_map", id, 1), i);
                if (!inserted && change_length(i) > change_length(it->second))
                    it->second = i;
            } else if (hotend_rack)
                purge.filament_change_length = change_length(i);
            purges.push_back(purge);
        }
        if (longest_by_nozzle.size() == 2) {
            size_t first = longest_by_nozzle.begin()->second, second = longest_by_nozzle.rbegin()->second;
            if (change_length(first) < change_length(second))
                std::swap(first, second);
            purges[first].filament_change_length = change_length(first);
            if (change_to_first)
                purges[second].filament_change_length = change_length(second);
        }
    }

    const double min_depth      = WipeTower::get_limit_depth_by_height(float(max_object_height));
    // The Type1 tower lays its lines at prime_tower_line_width when set (WipeTower::set_extruder).
    const float  configured_line_width = type1 ? float(opt_float("prime_tower_line_width")) : 0.f;
    const float  perimeter_width = WipeTower::perimeter_width(float(nozzle_diameter), configured_line_width);
    // With nothing to purge, plan_tower_new sizes the tower for wrapping detection or the
    // stability minimum; WipeTower2 only knows the latter.
    const double idle_depth = (type1 && wrapping && !smooth_timelapse) ? WipeTower::get_wrapping_detection_depth() : min_depth;
    if (regions.second > EPSILON) {
        if (rib_wall)
            footprint.width = footprint.depth = WipeTower::rib_footprint_side(regions.first, regions.second, float(rib_width),
                                                                              float(extra_rib_length), float(max_object_height));
        else {
            footprint.width = regions.first;
            footprint.depth = regions.second;
        }
    } else if (rib_wall) {
        // Both planners square the tower to the purge area and extend the ribs, not the body,
        // below the stability minimum.
        double side;
        if (!purges.empty())
            side = WipeTower::estimate_rib_tower_bbox_side(purges, float(width), float(layer_height), float(nozzle_diameter), float(extra_spacing), float(rib_width), float(extra_rib_length), float(max_object_height), configured_line_width, change_to_first);
        else {
            // Type2 squares the tower from its purges, then lays them again at the new width. With
            // nothing to purge (a lone filament kept for timelapse or wrapping) size for the idle depth.
            double square = idle_depth;
            double depth  = idle_depth;
            if (!type1 && purge_count > 0) {
                square = std::ceil(std::sqrt(type2_depth(width) * width) / perimeter_width) * perimeter_width;
                depth  = type2_depth(square);
            }
            side = WipeTower::rib_footprint_side(float(square), float(depth), float(rib_width), float(extra_rib_length), float(max_object_height));
        }
        footprint.width = footprint.depth = side;
    } else {
        double depth;
        if (type1) {
            // plan_tower_new stretches a short purge stack to the stability minimum behind its
            // leading perimeter width.
            depth = purges.empty() ? idle_depth : std::max(min_depth + perimeter_width, double(WipeTower::estimate_tower_blocks_depth(purges, float(width), float(layer_height), float(nozzle_diameter), float(extra_spacing), configured_line_width, change_to_first)));
        } else {
            depth = std::max(min_depth, double(type2_depth(width)));
        }
        footprint.width = width;
        footprint.depth = depth;
    }

    footprint.brim_width = opt_float("prime_tower_brim_width");
    if (footprint.brim_width < 0)
        footprint.brim_width = WipeTower::get_auto_brim_by_height(float(max_object_height));
    footprint.brim_width = WipeTower::estimate_brim_real_width(float(footprint.brim_width), float(nozzle_diameter), float(first_layer_height > EPSILON ? first_layer_height : layer_height), !type1, configured_line_width);
    return footprint;
}

std::optional<Point> nearest_clear_wipe_tower_anchor(const BoundingBox &anchor_bounds, const Polygon &footprint,
                                                     const Polygons &obstacles, const Point &target)
{
    // The anchors that put the footprint on a convex obstacle form the obstacle grown by the
    // reflected footprint. For two convex shapes that Minkowski sum is the hull of the
    // differences of their vertices.
    const Polygon tower = Geometry::convex_hull(footprint.points);
    Polygons      blocked;
    blocked.reserve(obstacles.size());
    for (const Polygon &obstacle : obstacles) {
        Points differences;
        differences.reserve(obstacle.size() * tower.size());
        for (const Point &o : obstacle.points)
            for (const Point &f : tower.points)
                differences.emplace_back(o - f);
        blocked.emplace_back(Geometry::convex_hull(std::move(differences)));
    }

    // Grown by a hair so bounds pinned to one coordinate on a cramped plate still have an area.
    BoundingBox bounds = anchor_bounds;
    bounds.offset(SCALED_EPSILON);
    const ExPolygons clear = diff_ex(Polygons{ bounds.polygon() }, blocked);

    std::optional<Point> nearest;
    double               nearest_distance = std::numeric_limits<double>::max();
    for (const ExPolygon &region : clear) {
        if (region.contains(target))
            return target;
        for (const Line &edge : to_lines(region)) {
            Point        closest;
            const double distance = edge.distance_to_squared(target, &closest);
            if (distance < nearest_distance) {
                nearest_distance = distance;
                nearest          = closest;
            }
        }
    }
    return nearest;
}

} // namespace Slic3r
