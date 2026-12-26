#include "FilamentMixer.hpp"
#ifdef _WIN32
// Keep this first. A header below reaches boost/regex, whose w32_regex_traits
// needs the Win32 types declared already.
#include <Windows.h>
#endif

#include "PrintBase.hpp"
#include <utility>
#include <string>
#include <mutex>
#include <vector>
#include "libslic3r.h"
#include "calib.hpp"
#include <cassert>
#include "CustomGCode.hpp"
#include "ObjectID.hpp"
#include <cstddef>
#include "Point.hpp"
#include "Polygon.hpp"
#include "Geometry.hpp"
#include <map>
#include <cmath>
#include <Eigen/Geometry>
#include <set>
#include "Slicing.hpp"
#include <cstdlib>
#include "TriangleSelector.hpp"
#include "GCode/AdaptivePAProcessor.hpp"
#include <exception>
#include <ostream>
#include "ExPolygon.hpp"
#include "Layer.hpp"
#include "LaneLayout.hpp"
#include "FilamentGroup.hpp"
#include <memory>
#include "FilamentGroupUtils.hpp"
#include "MultiNozzleUtils.hpp"
#include <chrono>
#include <optional>
#include "GCode/GCodeProcessor.hpp"
#include "GCode/ThumbnailData.hpp"
#include "ExtrusionEntity.hpp"
#include <math.h>
#include "CommonDefs.hpp"
#include <ios>
#include <iomanip>
#include <tuple>
#include "Surface.hpp"
#include "Circle.hpp"
#include "Polyline.hpp"
#include "ArcFitter.hpp"
#include <cstdio>
#include <boost/filesystem/operations.hpp>
#include <boost/thread/lock_types.hpp>
#include <iterator>
#include "TriangleMesh.hpp"
#include "Config.hpp"
#include "Exception.hpp"
#include "IMEXHelpers.hpp"
#include "IMEXZones.hpp"
#include "AdaptiveLayerMerge.hpp"
#include "Print.hpp"
#include "AdaptiveLayerMerge.hpp"
#include "BoundingBox.hpp"
#include "Brim.hpp"
#include "ClipperUtils.hpp"
#include "ExclusionVolumeGeometry.hpp"
#include "Extruder.hpp"
#include "FilamentMixer.hpp"
#include "Flow.hpp"
#include "Geometry/ConvexHull.hpp"
#include "I18N.hpp"
#include "LifecycleEvents.hpp"
#include "MachineTopology.hpp"
#include "ParallelForFirstError.hpp"
#include "ShortestPath.hpp"
#include "Thread.hpp"
#include "Time.hpp"
#include "GCode.hpp"
#include "BeltGCode.hpp"
#include "BeltTransform.hpp"
#include "GCode/WipeTower.hpp"
#include "GCode/WipeTower2.hpp"
#include "GCode/WipeTowerMultiDiameter.hpp"
#include "GCode/WipeTowerEstimate.hpp"
#include "Utils.hpp"
#include "PrintConfig.hpp"
#include "MaterialType.hpp"
#include "Model.hpp"
#include "format.hpp"
#include "LocalesUtils.hpp"
#include <float.h>

#include <algorithm>
#include <limits>
#include <numeric>
#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <sstream>
#include <boost/filesystem/path.hpp>
#include <boost/format.hpp>
#include <boost/log/trivial.hpp>
#include <boost/regex.hpp>
#include <boost/nowide/fstream.hpp>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

//BBS: add json support
#include "nlohmann/json.hpp"

#include "GCode/ConflictChecker.hpp"

#include <codecvt>
#include "Format/STEP.hpp"
#include "PlaceholderParser.hpp"
#include "SurfaceCollection.hpp"
#include "BeltBrim.hpp"

namespace fs = boost::filesystem;

using namespace nlohmann;

// Mark string for localization and translate.
#define L(s) Slic3r::I18N::translate(s)

namespace Slic3r {

Print::SlicingPipelineHookFn Print::s_slicing_pipeline_hook_fn = nullptr;

template class PrintState<PrintStep, psCount>;
template class PrintState<PrintObjectStep, posCount>;

PrintRegion::PrintRegion(const PrintRegionConfig &config) : PrintRegion(config, config.hash()) {}
PrintRegion::PrintRegion(PrintRegionConfig &&config) : PrintRegion(std::move(config), config.hash()) {}

static std::vector<BedExcludeRegion> translated_bed_exclusion_volumes(const Print &print)
{
    std::vector<BedExcludeRegion> regions = get_bed_excluded_regions(print.config());
    const Point print_origin(scale_(print.get_plate_origin().x()), scale_(print.get_plate_origin().y()));

    for (BedExcludeRegion &region : regions)
        region.polygon.translate(print_origin);

    return regions;
}

static std::vector<std::vector<BedExcludeRegion>> translated_bed_exclusion_volumes_by_extruder(const Print &print)
{
    std::vector<std::vector<BedExcludeRegion>> regions_by_extruder = get_bed_excluded_regions_by_extruder(print.config());
    const Point print_origin(scale_(print.get_plate_origin().x()), scale_(print.get_plate_origin().y()));
    for (std::vector<BedExcludeRegion> &regions : regions_by_extruder)
        for (BedExcludeRegion &region : regions)
            region.polygon.translate(print_origin);
    return regions_by_extruder;
}

struct BedExclusionCollision
{
    size_t extruder_id;
    bool   collision_volume;
};

static bool intersects_bed_exclusion_purpose(
    const ModelInstance &instance,
    const std::vector<BedExcludeRegion> &regions,
    const bool collision_volume)
{
    return std::any_of(regions.begin(), regions.end(), [&](const BedExcludeRegion &region) {
        return region.is_collision_volume() == collision_volume &&
               instance.intersects_bed_exclude_region(region);
    });
}

static std::optional<BedExclusionCollision> colliding_bed_exclusion(
    const Print &print,
    const PrintObject &print_object,
    const ModelInstance &instance,
    const std::vector<std::vector<BedExcludeRegion>> &regions_by_extruder)
{
    if (regions_by_extruder.empty())
        return std::nullopt;

    // The legacy area is shared by every nozzle. Report it with Orca's
    // established wording even when opt-in collision volumes coexist.
    if (intersects_bed_exclusion_purpose(instance, regions_by_extruder.front(), false))
        return BedExclusionCollision{ 0, false };

    const bool automatic = is_auto_filament_map_mode(print.get_filament_map_mode());
    if (automatic && print.filament_map_assigns_tools()) {
        // The slicer's automatic grouping owns the concrete filament assignment and
        // the config starts with a non-authoritative [1, 1, ...] seed. Its
        // geometric-unprintable input steers individual filaments away from
        // colliding nozzles; validation only blocks an object when no nozzle
        // can print it.
        std::optional<size_t> first_collision;
        for (size_t extruder_id = 0; extruder_id < regions_by_extruder.size(); ++extruder_id) {
            if (!intersects_bed_exclusion_purpose(instance, regions_by_extruder[extruder_id], true))
                return std::nullopt;
            if (!first_collision.has_value())
                first_collision = extruder_id;
        }
        return first_collision.has_value() ?
            std::optional<BedExclusionCollision>(BedExclusionCollision{ *first_collision, true }) : std::nullopt;
    }

    // A mixed filament prints with its component filaments.
    const std::vector<unsigned int> filament_ids = expand_mixed_filaments(print_object.printing_extruders(),
        print.config().filament_is_mixed.values, print.config().filament_mixed_components.values);
    for (const unsigned int filament_id : filament_ids) {
        const int resolved_extruder = bed_exclusion_extruder_for_filament(
            filament_id, print.get_filament_maps(), print.get_filament_map_mode(), print.filament_map_assigns_tools(),
            true, regions_by_extruder.size());
        if (resolved_extruder < 0)
            continue;
        const size_t extruder_id = size_t(resolved_extruder);
        if (intersects_bed_exclusion_purpose(instance, regions_by_extruder[extruder_id], true))
            return BedExclusionCollision{ extruder_id, true };
    }
    return std::nullopt;
}

static Polygons full_height_bed_exclusion_polygons(const std::vector<BedExcludeRegion> &regions)
{
    Polygons out;
    for (const BedExcludeRegion &region : regions)
        if (! region.has_z_range)
            out.emplace_back(region.polygon);
    return out;
}

//BBS
// ORCA: Now this is a parameter
//float Print::min_skirt_length = 0;

struct FilamentType {
    std::string name;
    int min_temp;
    int max_temp;
    std::string temp_type;
};

void Print::clear()
{
	std::scoped_lock<std::mutex> lock(this->state_mutex());
    // The following call should stop background processing if it is running.
    this->invalidate_all_steps();
	for (PrintObject *object : m_objects)
		delete object;
	m_objects.clear();
    m_print_regions.clear();
    m_model.clear_objects();
    m_statistics_by_extruder_count.clear();
    m_same_shrinkage_compensations = false;
    m_shrinkage_compensation = Vec3d::Ones();
}

bool Print::has_tpu_filament() const
{
    for (unsigned int filament_id : m_wipe_tower_data.tool_ordering.all_extruders()) {
        std::string filament_name = m_config.filament_type.get_at(filament_id);
        if (filament_name == "TPU") {
            return true;
        }
    }
    return false;
}

// Called by Print::apply().
// This method only accepts PrintConfig option keys.
bool Print::invalidate_state_by_config_options(const ConfigOptionResolver & /* new_config */, const std::vector<t_config_option_key> &opt_keys)
{
    if (opt_keys.empty())
        return false;

    // Cache the plenty of parameters, which influence the G-code generator only,
    // or they are only notes not influencing the generated G-code.
    static std::unordered_set<std::string> steps_gcode = {
        // Belt printer G-code axis remap (only affects G-code output, not slicing).
        "gcode_remap_x",
        "gcode_remap_y",
        "gcode_remap_z",
        // Machine-frame transform (derived from belt tilt; only affects G-code output).
        "belt_frame_tilt_decouple", "belt_frame_tilt_angle",
        // Only opens an edge of the bed containment checks, which include the G-code bed check, like printable_area.
        "belt_printer_infinite_y",
        //BBS
        "additional_cooling_fan_speed",
        "reduce_crossing_wall",
        "max_travel_detour_distance",
        "printable_area",
        "thumbnail_size",
        "before_layer_change_gcode",
        "enable_pressure_advance",
        "pressure_advance",
        "enable_overhang_bridge_fan",
        "overhang_fan_speed",
        "overhang_fan_threshold",
        "slow_down_for_layer_cooling",
        "default_acceleration",
        "deretraction_speed",
        "close_fan_the_first_x_layers",
        "machine_end_gcode",
        "printing_by_object_gcode",
        "filament_end_gcode",
        "post_process",
        // "plugins" is the derived manifest backing the plugin-picker options; on its own it only
        // affects G-code export. The specific option (e.g. slicing_pipeline_plugin) drives any re-slice.
        "plugins",
        "extruder_clearance_height_to_rod",
        "extruder_clearance_height_to_lid",
        "extruder_clearance_radius",
        "nozzle_height",
        "extruder_colour",
        "filament_flow_ratio",
        "filament_max_external_volumetric_speed",
        "reduce_fan_stop_start_freq",
        "dont_slow_down_outer_wall",
        "fan_cooling_layer_time",
        "full_fan_speed_layer",
        "initial_layer_fan_speed",
        "fan_kickstart",
        "part_cooling_fan_min_pwm",
        "fan_speedup_overhangs",
        "fan_speedup_time",
        "filament_colour",
        "default_filament_colour",
        "filament_diameter",
         "volumetric_speed_coefficients",
        "filament_density",
        "filament_cost",
        "filament_notes",
        "outer_wall_acceleration",
        "inner_wall_acceleration",
        "initial_layer_acceleration",
        "top_surface_acceleration",
        "bridge_acceleration",
        "travel_acceleration",
        "sparse_infill_acceleration",
        "internal_solid_infill_acceleration",
        // BBS
        "supertack_plate_temp_initial_layer",
        "cool_plate_temp_initial_layer",
        "textured_cool_plate_temp_initial_layer",
        "eng_plate_temp_initial_layer",
        "hot_plate_temp_initial_layer",
        "textured_plate_temp_initial_layer",
        "gcode_add_line_number",
        "layer_change_gcode",
        "time_lapse_gcode",
        "wrapping_detection_gcode",
        "fan_min_speed",
        "fan_max_speed",
        "printable_height",
        "slow_down_min_speed",
        "max_volumetric_extrusion_rate_slope",
        "max_volumetric_extrusion_rate_slope_segment_length",
        "extrusion_rate_smoothing_external_perimeter_only",
        "reduce_infill_retraction",
        "filename_format",
        "retraction_minimum_travel",
        "retract_before_wipe",
        // Orca:
        "retract_after_wipe",
        "retract_when_changing_layer",
        "retraction_length",
        "retract_length_toolchange",
        "z_hop",
        "travel_slope",
        "retract_lift_above",
        "retract_lift_below", 
        "retract_lift_enforce",
        "retract_restart_extra",
        "retract_restart_extra_toolchange",
        "retraction_speed",
        "use_firmware_retraction",
        "slow_down_layer_time",
        "standby_temperature_delta",
        "preheat_time",
        "preheat_steps",
        "machine_start_gcode",
        "filament_start_gcode",
        "change_filament_gcode",
        "wipe",
        // BBS
        "wipe_distance",
        "curr_bed_type",
        "nozzle_volume",
        "nozzle_hrc",
        "required_nozzle_HRC",
        "upward_compatible_machine",
        "is_infill_first",
        // Orca
        "chamber_temperature",
        "chamber_minimal_temperature",
        "thumbnails",
        "thumbnails_format",
        "center_of_surface_pattern",
        "separated_infills",
        "seam_gap",
        "role_based_wipe_speed",
        "wipe_speed",
        "use_relative_e_distances",
        "accel_to_decel_enable",
        "accel_to_decel_factor",
        "wipe_on_loops",
        "wipe_inward",
        "wipe_inward_distance",
        "gcode_comments",
        "high_precision_gcode",
        "gcode_label_objects", 
        "exclude_object",
        "exclude_object_tolerance",
        "gcode_overhangs",
        "support_material_interface_fan_speed",
        "internal_bridge_fan_speed", // ORCA: Add support for separate internal bridge fan speed control
        "ironing_fan_speed",
        "single_extruder_multi_material_priming",
        "activate_air_filtration",
        "activate_air_filtration_during_print",
        "activate_air_filtration_on_completion",
        "during_print_exhaust_fan_speed",
        "complete_print_exhaust_fan_speed",
        "activate_chamber_temp_control",
        "support_chamber_temp_control",
        "manual_filament_change",
        "disable_m73",
        "use_firmware_retraction",
        "enable_long_retraction_when_cut",
        "long_retractions_when_cut",
        "retraction_distances_when_cut",
        "filament_long_retractions_when_cut",
        "filament_retraction_distances_when_cut",
        "grab_length",
        "bed_temperature_formula",
        "filament_notes",
        "process_notes",
        "printer_notes",
        "use_3mf",
        // Spiral vase post-processing (global print settings).
        "spiral_mode_smooth",
        "spiral_mode_max_xy_smoothing",
        "spiral_starting_flow_ratio",
        "spiral_finishing_flow_ratio",
    };

    static std::unordered_set<std::string> steps_ignore = {
        // Which printer asset packs and printer plugins the printer preset uses: no influence on slicing.
        "printer_asset_plugins",
        "printer_plugins",
    };
    static const std::unordered_set<std::string> steps_exclusion_geometry = {
        "bed_exclude_area",
        "bed_exclude_volumes",
        "bed_exclude_volume_mode",
        "extruder_bed_exclude_volumes",
        "extruder_offset"
    };

    std::vector<PrintStep> steps;
    std::vector<PrintObjectStep> osteps;
    bool invalidated = false;

    for (const t_config_option_key &opt_key : opt_keys) {
        if (steps_exclusion_geometry.find(opt_key) != steps_exclusion_geometry.end()) {
            // Exclusions are consumed while generating brims, support, tree
            // support and wipe-tower geometry, not only during final export.
            steps.emplace_back(psWipeTower);
            steps.emplace_back(psSkirtBrim);
            osteps.emplace_back(posSupportMaterial);
            osteps.emplace_back(posSimplifySupportPath);
        } else if (steps_gcode.find(opt_key) != steps_gcode.end()) {
            // These options only affect G-code export or they are just notes without influence on the generated G-code,
            // so there is nothing to invalidate.
            steps.emplace_back(psGCodeExport);
        } else if (steps_ignore.find(opt_key) != steps_ignore.end()) {
            // These steps have no influence on the G-code whatsoever. Just ignore them.
        } else if (
               opt_key == "skirt_type"
            || opt_key == "skirt_loops"
            || opt_key == "skirt_speed"
            || opt_key == "skirt_height"
            || opt_key == "min_skirt_length"
            || opt_key == "single_loop_draft_shield"
            || opt_key == "draft_shield"
            || opt_key == "skirt_distance"
            || opt_key == "skirt_start_angle"
            || opt_key == "ooze_prevention"
            || opt_key == "wipe_tower_x"
            || opt_key == "wipe_tower_y"
            || opt_key == "wipe_tower_rotation_angle") {
            // The tower gcode itself is position-independent (position and rotation are applied
            // at export), except that the wait_for_temp_on_wipe_tower park bakes a bed-relative
            // side choice into it (WipeTower2::toolchange_Change) — regenerate it when the tower
            // moves. Gating on the old config is safe: both inputs of wait_for_temp_enabled
            // invalidate psWipeTower themselves when they are part of the same diff.
            if ((opt_key == "wipe_tower_x" || opt_key == "wipe_tower_y" || opt_key == "wipe_tower_rotation_angle")
                && WipeTower2::wait_for_temp_enabled(m_config))
                steps.emplace_back(psWipeTower);
            steps.emplace_back(psSkirtBrim);
        } else if (
               opt_key == "slicing_pipeline_plugin"
            || opt_key == "print_plugin_config_overrides"
            || opt_key == "initial_layer_print_height"
            || opt_key == "extruder_layer_height"
            || opt_key == "nozzle_diameter"
            // Multi-diameter mode of a rack printer, as Bambu Studio: the nozzle of a filament sets the layer grid,
            // the merge groups and every flow of the objects, so they are sliced again. The prime tower and the
            // skirt of the mode follow the same selection.
            || opt_key == "filament_diameter_map"
            || opt_key == "multi_nozzle_diameter_mode"
            || opt_key == "filament_shrink"
            || opt_key == "filament_shrinkage_compensation_z"
            || opt_key == "resolution"
            || opt_key == "precise_z_height"
            // Spiral Vase forces different kind of slicing than the normal model:
            // In Spiral Vase mode, holes are closed and only the largest area contour is kept at each layer.
            // Therefore toggling the Spiral Vase on / off requires complete reslicing.
            || opt_key == "spiral_mode"
            // Build plate tilt changes slicing plane orientation.
            || opt_key == "build_plate_tilt_x"
            || opt_key == "build_plate_tilt_y"
            // Belt printer transform options change the mesh geometry before slicing.
            || opt_key == "belt_printer"
            || opt_key == "belt_slice_rotation"
            || opt_key == "belt_slice_rotation_angle"
            || opt_key == "range_spiral_mode") {
            if (opt_key == "filament_diameter_map" || opt_key == "multi_nozzle_diameter_mode")
                invalidated |= this->invalidate_all_steps();
            osteps.emplace_back(posSlice);
        } else if (
               opt_key == "belt_support_floor_offset") {
            osteps.emplace_back(posSupportMaterial);
        } else if (
               opt_key == "filament_map"
            || opt_key == "filament_map_mode") {
            // A fixed lane can remap a filament without changing the object's slicing grid.
            // Re-slice when the tool choice affects geometry, limits or per-tool heights.
            const auto uniform = [](const auto &option) {
                const auto &v = option.values;
                return std::all_of(v.begin(), v.end(), [&](const auto &value) { return value == v.front(); });
            };
            if (opt_key == "filament_map_mode" || !uniform(m_config.nozzle_diameter) ||
                !uniform(m_config.min_layer_height) || !uniform(m_config.max_layer_height) ||
                has_bed_exclude_volumes(m_config) || m_range_layer_height_grid > 0. || has_extruder_layer_heights(m_config))
                osteps.emplace_back(posSlice);
            steps.emplace_back(psWipeTower);
            steps.emplace_back(psSkirtBrim);
        } else if (
               opt_key == "print_sequence"
            || opt_key == "filament_type"
            || opt_key == "chamber_temperature"
            || opt_key == "nozzle_temperature_initial_layer"
            || opt_key == "filament_minimal_purge_on_wipe_tower"
            || opt_key == "filament_max_volumetric_speed"
            || opt_key == "filament_adaptive_volumetric_speed"
            || opt_key == "filament_loading_speed"
            || opt_key == "filament_loading_speed_start"
            || opt_key == "filament_unloading_speed"
            || opt_key == "filament_unloading_speed_start"
            || opt_key == "filament_toolchange_delay"
            || opt_key == "filament_cooling_moves"
            || opt_key == "filament_stamping_loading_speed"
            || opt_key == "filament_stamping_distance"
            || opt_key == "filament_cooling_initial_speed"
            || opt_key == "filament_cooling_final_speed"
            || opt_key == "filament_ramming_parameters"
            || opt_key == "filament_multitool_ramming"
            || opt_key == "filament_multitool_ramming_volume"
            || opt_key == "filament_multitool_ramming_flow"
            || opt_key == "filament_max_volumetric_speed"
            || opt_key == "gcode_flavor"
            || opt_key == "single_extruder_multi_material"
            || opt_key == "nozzle_temperature"
            // BBS
            || opt_key == "supertack_plate_temp"
            || opt_key == "cool_plate_temp"
            || opt_key == "textured_cool_plate_temp"
            || opt_key == "eng_plate_temp"
            || opt_key == "hot_plate_temp"
            || opt_key == "textured_plate_temp"
            || opt_key == "enable_prime_tower"
            || opt_key == "enable_belt_purge_tower"
            || opt_key == "enable_wrapping_detection"
            || opt_key == "prime_tower_enable_framework"
            || opt_key == "prime_tower_width"
            || opt_key == "prime_tower_brim_width"
            || opt_key == "wipe_tower_type"
            || opt_key == "prime_tower_skip_points"
            || opt_key == "prime_tower_line_width"
            || opt_key == "prime_tower_feedrate_factor"
            || opt_key == "prime_tower_line_ironing"
            || opt_key == "filament_prime_tower_speed_factor_curve"
            || opt_key == "prime_tower_flat_ironing"
            || opt_key == "enable_tower_interface_features"
            || opt_key == "first_layer_print_sequence"
            || opt_key == "other_layers_print_sequence"
            || opt_key == "other_layers_print_sequence_nums" 
            || opt_key == "toolchange_ordering"
            || opt_key == "toolchange_cyclic_order"
            || opt_key == "toolchange_cyclic_first_layer"
            || opt_key == "toolchange_cyclic_reduce_purge"
            || opt_key == "extruder_ams_count"
            || opt_key == "extruder_nozzle_stats"
            || opt_key == "lane_feeds"
            || opt_key == "filament_nozzle_map"
            || opt_key == "filament_volume_map"
            || opt_key == "filament_adhesiveness_category"
            || opt_key == "filament_tower_interface_pre_extrusion_dist"
            || opt_key == "filament_tower_interface_pre_extrusion_length"
            || opt_key == "filament_tower_ironing_area"
            || opt_key == "filament_tower_interface_purge_volume"
            || opt_key == "filament_tower_interface_print_temp"
            || opt_key == "wipe_tower_bridging"
            || opt_key == "wipe_tower_extra_flow"
            || opt_key == "wipe_tower_no_sparse_layers"
            || opt_key == "wipe_tower_sparse_layers_combination"
            || opt_key == "flush_volumes_matrix"
            || opt_key == "prime_volume"
            || opt_key == "flush_into_infill"
            || opt_key == "flush_into_support"
            || opt_key == "belt_purge_tower_width"
            || opt_key == "initial_layer_infill_speed"
            || opt_key == "travel_speed"
            || opt_key == "travel_speed_z"
            || opt_key == "initial_layer_speed"
            || opt_key == "enable_volumetric_speeds"
            || opt_key == "initial_layer_volumetric_flow"
            || opt_key == "initial_layer_infill_volumetric_flow"
            || opt_key == "initial_layer_travel_speed"
            || opt_key == "initial_layer_travel_acceleration"
            || opt_key == "initial_layer_travel_jerk"
            || opt_key == "slow_down_layers"
            || opt_key == "idle_temperature"
            || opt_key == "wipe_tower_cone_angle"
            || opt_key == "wipe_tower_extra_spacing"
            || opt_key == "wipe_tower_max_purge_speed"
            || opt_key == "filament_idle_travel_cooling_enabled"
            || opt_key == "prime_tower_tail_speed_factor"
            || opt_key == "prime_tower_tail_slowdown_volume"
            || opt_key == "prime_tower_acceleration"
            || opt_key == "prime_tower_side_scrape"
            || opt_key == "prime_tower_side_scrape_face"
            || opt_key == "prime_tower_side_scrape_length"
            || opt_key == "prime_tower_side_scrape_height"
            || opt_key == "prime_tower_side_scrape_speed"
            || opt_key == "prime_tower_side_scrape_wall_gap"
            || opt_key == "prime_tower_side_scrape_point_spacing"
            || opt_key == "prime_tower_side_scrape_along_length"
            || opt_key == "wipe_tower_wall_type"
            || opt_key == "wipe_tower_extra_rib_length"
            || opt_key == "wipe_tower_rib_width"
            || opt_key == "wipe_tower_fillet_wall"
            || opt_key == "wipe_tower_filament"
            || opt_key == "wiping_volumes_extruders"
            || opt_key == "enable_filament_ramming"
            || opt_key == "tool_change_on_wipe_tower"
            || opt_key == "wait_for_temp_on_wipe_tower"
            || opt_key == "purge_in_prime_tower"
            || opt_key == "z_offset"
            || opt_key == "support_multi_bed_types"
            ) {
            steps.emplace_back(psWipeTower);
            steps.emplace_back(psSkirtBrim);
        } else if (opt_key == "filament_soluble"
                || opt_key == "filament_is_support"
                || opt_key == "filament_printable"
                || opt_key == "filament_change_length"
                || opt_key == "independent_support_layer_height") {
            steps.emplace_back(psWipeTower);
            // Soluble support interface / non-soluble base interface produces non-soluble interface layers below soluble interface layers.
            // Thus switching between soluble / non-soluble interface layer material may require recalculation of supports.
            //FIXME Killing supports on any change of "filament_soluble" is rough. We should check for each object whether that is necessary.
            osteps.emplace_back(posSupportMaterial);
            osteps.emplace_back(posSimplifySupportPath);
        } else if (
               opt_key == "initial_layer_line_width"
            || opt_key == "initial_layer_infill_line_width"
            || opt_key == "min_layer_height"
            || opt_key == "max_layer_height"
            //|| opt_key == "resolution"
            //BBS: when enable arc fitting, we must re-generate perimeter
            || opt_key == "enable_arc_fitting"
            || opt_key == "print_order"
            || opt_key == "wall_sequence") {
            osteps.emplace_back(posPerimeters);
            osteps.emplace_back(posEstimateCurledExtrusions);
            osteps.emplace_back(posInfill);
            osteps.emplace_back(posSupportMaterial);
			osteps.emplace_back(posSimplifyPath);
            osteps.emplace_back(posSimplifyInfill);
            osteps.emplace_back(posSimplifySupportPath);
            steps.emplace_back(psSkirtBrim);
        }
        else if (opt_key == "z_hop_types") {
            osteps.emplace_back(posDetectOverhangsForLift);
        }
        // The bed-zone colour scheme and the advisory margin bands are drawn from the printer
        // config but never reach the slice: compute_imex_zone_layout keeps the margin out of
        // primary_zone_box, which is the only part of the layout update_imex_slice_offset reads.
        // imex_tool_layout does move that box, so it is left to the fallback below.
        else if (opt_key == "imex_viz_theme" || opt_key == "imex_carriage_margin") {
        } else {
            // for legacy, if we can't handle this option let's invalidate all steps
            //FIXME invalidate all steps of all objects as well?
            invalidated |= this->invalidate_all_steps();
            // Continue with the other opt_keys to possibly invalidate any object specific steps.
        }
    }

    sort_remove_duplicates(steps);
    for (PrintStep step : steps)
        invalidated |= this->invalidate_step(step);
    sort_remove_duplicates(osteps);
    for (PrintObjectStep ostep : osteps)
        for (PrintObject *object : m_objects)
            invalidated |= object->invalidate_step(ostep);

    return invalidated;
}

void Print::set_calib_params(const Calib_Params& params) {
    m_calib_params = params;
    m_calib_params.mode = params.mode;
}

bool Print::invalidate_step(PrintStep step)
{
	bool invalidated = Inherited::invalidate_step(step);
    // Propagate to dependent steps.
    if (step != psGCodeExport)
        invalidated |= Inherited::invalidate_step(psGCodeExport);
    return invalidated;
}

// returns true if an object step is done on all objects
// and there's at least one object
bool Print::is_step_done(PrintObjectStep step) const
{
    if (m_objects.empty())
        return false;
    std::scoped_lock<std::mutex> lock(this->state_mutex());
    for (const PrintObject *object : m_objects)
        if (! object->is_step_done_unguarded(step))
            return false;
    return true;
}

// returns 0-based indices of used extruders
std::vector<unsigned int> Print::object_extruders() const
{
    std::vector<unsigned int> extruders;
    extruders.reserve(m_print_regions.size() * m_objects.size() * 3);

    //Orca: Collect extruders from all regions.
    for (const PrintObject *object : m_objects)
		for (const PrintRegion &region : object->all_regions())
        	region.collect_object_printing_extruders(*this, extruders);

    for (const PrintObject* object : m_objects)
        append_model_object_extruders(*object->model_object(), extruders);
    sort_remove_duplicates(extruders);
    return extruders;
}

// Appends 0-based indices of the filaments assigned to the volumes of model_object (painting included) and to its height ranges.
void Print::append_model_object_extruders(const ModelObject &mo, std::vector<unsigned int> &extruders)
{
    for (const ModelVolume* mv : mo.volumes) {
        std::vector<int> volume_extruders = mv->get_extruders();
        for (int extruder : volume_extruders) {
            assert(extruder > 0);
            extruders.push_back(extruder - 1);
        }
    }

    // layer range
    for (auto layer_range : mo.layer_config_ranges) {
        if (layer_range.second.has("extruder")) {
            //BBS: actually when user doesn't change filament by height range(value is default 0), height range should not save key "extruder".
            //Don't know why height range always save key "extruder" because of no change(should only save difference)...
            //Add protection here to avoid overflow
            auto value = layer_range.second.option("extruder")->getInt();
            if (value > 0)
                extruders.push_back(value - 1);
        }
    }
}

// returns 0-based indices of used extruders
std::vector<unsigned int> Print::support_material_extruders() const
{
    std::vector<unsigned int> extruders;
    bool support_uses_current_extruder = false;
    // BBS
    auto num_extruders = (unsigned int)m_config.filament_diameter.size();

    for (PrintObject *object : m_objects) {
        if (object->has_support_material() && append_support_extruders(object->config(), num_extruders, extruders))
            support_uses_current_extruder = true;
    }

    if (support_uses_current_extruder)
        // Add all object extruders to the support extruders as it is not know which one will be used to print supports.
        append(extruders, this->object_extruders());

    sort_remove_duplicates(extruders);
    return extruders;
}

// Appends 0-based indices of the support and support interface filaments of an object printing support material.
// Returns true if support or support interface is printed with the filament of the object.
bool Print::append_support_extruders(const PrintObjectConfig &config, unsigned int num_extruders, std::vector<unsigned int> &extruders)
{
    bool uses_current_extruder = false;
    assert(config.support_filament >= 0);
    if (config.support_filament == 0)
        uses_current_extruder = true;
    else {
        unsigned int i = (unsigned int)config.support_filament - 1;
        extruders.emplace_back((i >= num_extruders) ? 0 : i);
    }
    assert(config.support_interface_filament >= 0);
    if (config.support_interface_filament == 0)
        uses_current_extruder = true;
    else {
        unsigned int i = (unsigned int)config.support_interface_filament - 1;
        extruders.emplace_back((i >= num_extruders) ? 0 : i);
    }
    return uses_current_extruder;
}

// returns 0-based indices of used extruders
std::vector<unsigned int> Print::extruders(bool conside_custom_gcode) const
{
    std::vector<unsigned int> extruders = this->object_extruders();
    append(extruders, this->support_material_extruders());
    for (const PrintObject *object : m_objects)
        if (object->config().brim_filament_id.value > 0 &&
            ((object->has_brim() && !m_config.belt_printer.value) || object->has_belt_brim()))
            extruders.push_back(object->config().brim_filament_id.value - 1);

    if (conside_custom_gcode)
        this->append_tool_change_extruders(extruders);
    // The supports and the brim list the object filaments again. Count each one once for the wipe tower filament.
    sort_remove_duplicates(extruders);
    this->append_wipe_tower_extruder(extruders);
    sort_remove_duplicates(extruders);
    return extruders;
}

// Appends 0-based indices of the filaments the tool changes of the current plate switch to.
void Print::append_tool_change_extruders(std::vector<unsigned int> &extruders) const
{
    if (!CustomGCode::tool_changes_active(m_full_print_config))
        return;
    //BBS
    int num_extruders = m_config.filament_colour.size();
    if (m_model.plates_custom_gcodes.find(m_model.curr_plate_index) != m_model.plates_custom_gcodes.end()) {
        for (auto item : m_model.plates_custom_gcodes.at(m_model.curr_plate_index).gcodes) {
            if (item.type == CustomGCode::Type::ToolChange && item.extruder <= num_extruders)
                extruders.push_back((unsigned int)(item.extruder - 1));
        }
    }
}

void Print::append_wipe_tower_extruder(std::vector<unsigned int> &extruders) const
{
    // If a wipe tower filament is explicitly set, ensure it participates in tool ordering.
    if (has_wipe_tower() && config().wipe_tower_filament != 0 && extruders.size() > 1) {
        assert(config().wipe_tower_filament > 0 && config().wipe_tower_filament <= int(config().filament_diameter.size()));
        extruders.emplace_back(config().wipe_tower_filament - 1); // config value is 1-based
    }
}

bool Print::uses_multiple_nozzle_diameters() const
{
    // Sliced straight at the one nozzle's band height, every layer is already what that nozzle prints.
    return multi_nozzle_diameter_mode_enabled(m_full_print_config) && m_single_diameter_layering_nozzle <= EPSILON;
}

std::vector<unsigned int> Print::printed_filaments() const
{
    // Objects, supports, a chosen brim filament and a chosen prime tower filament. Custom tool changes do not
    // take effect in multi-diameter mode, see CustomGCode::tool_changes_active().
    return this->extruders();
}

// Multi-diameter mode, as Bambu Studio (Print::resolve_single_diameter_layering_nozzle): a plate printing with one
// nozzle diameter only is sliced at that nozzle's band height instead of on the fine grid.
double Print::resolve_single_diameter_layering_nozzle() const
{
    if (! multi_nozzle_diameter_mode_enabled(m_full_print_config) || m_objects.empty())
        return 0.;

    const std::vector<unsigned int> filaments = this->printed_filaments();
    if (filaments.empty() || has_multiple_used_nozzle_diameters(m_config, filaments))
        return 0.;
    const double diameter = nozzle_diameter_for_filament(m_config, filaments.front() + 1);
    if (diameter <= EPSILON)
        return 0.;
    // The skirt, the brims and the first-layer checks of the G-code export lay one first layer for the whole plate.
    // An object whose layer height falls outside the nozzle's printable window gets a larger band, and with it a
    // first layer of its own, so such a plate keeps the merge path, where every object starts on the first grid step.
    const double first_layer_height = m_objects.front()->compute_slicing_parameters(diameter).first_print_layer_height;
    if (std::any_of(m_objects.begin() + 1, m_objects.end(), [diameter, first_layer_height](const PrintObject *object) {
            return std::abs(object->compute_slicing_parameters(diameter).first_print_layer_height - first_layer_height) > EPSILON;
        }))
        return 0.;
    // Variable layer height profiles and height ranges are scaled like the object's layer height, by the ratio of
    // the nozzle's band to the authored height. A profile leaving the nozzle's printable window keeps the merge path.
    bool has_custom_layering = false;
    for (const PrintObject *object : m_objects) {
        const ModelObject *model_object = object->model_object();
        if (! model_object->has_custom_layering())
            continue;
        has_custom_layering = true;
        if (! custom_layer_heights_within_limits(object->compute_slicing_parameters(diameter),
                                                 model_object->layer_height_profile.get(), model_object->layer_config_ranges))
            return 0.;
    }
    // A prime tower merges the objects' commensurate custom layer heights only through the merge planning of the
    // fine grid. Sliced straight, the objects have to lay identical Z series, otherwise such a plate keeps the
    // merge path.
    if (has_custom_layering && m_objects.size() > 1 && this->has_wipe_tower()) {
        std::vector<coordf_t> reference_layers;
        for (const PrintObject *object : m_objects) {
            const SlicingParameters params = object->compute_slicing_parameters(diameter);
            std::vector<coordf_t> profile;
            PrintObject::update_layer_height_profile(*object->model_object(), params, profile);
            std::vector<coordf_t> layers = generate_object_layers(params, profile, object->config().precise_z_height.value);
            if (reference_layers.size() < layers.size())
                std::swap(reference_layers, layers);
            // The shorter series has to be a prefix of the taller one, as Print::validate() requires.
            for (size_t i = 0; i < layers.size(); ++i)
                if (std::abs(layers[i] - reference_layers[i]) > 0.5 * EPSILON)
                    return 0.;
        }
    }
    return diameter;
}

unsigned int Print::num_object_instances() const
{
	unsigned int instances = 0;
    for (const PrintObject *print_object : m_objects)
        instances += (unsigned int)print_object->instances().size();
    return instances;
}

bool Print::uses_multiple_nozzle_diameters() const
{
    if (!multi_nozzle_diameter_mode_enabled(m_full_print_config))
        return false;

    // Regions and object configs only: this is queried from inside the per-object slicing steps, which
    // run in parallel, while Print::extruders() reaches into the model volumes' lazy caches.
    std::vector<unsigned int> filaments;
    for (const PrintRegion *region : m_print_regions)
        region->collect_object_printing_extruders(*this, filaments);
    for (const PrintObject *object : m_objects)
        if (object->has_support_material()) {
            // A "don't care" support filament prints with one of the filaments collected above.
            if (object->config().support_filament > 0)
                filaments.emplace_back((unsigned int) object->config().support_filament - 1);
            if (object->config().support_interface_filament > 0)
                filaments.emplace_back((unsigned int) object->config().support_interface_filament - 1);
        }
    sort_remove_duplicates(filaments);
    if (has_multiple_used_nozzle_diameters(m_config, filaments))
        return true;

    // A plate using one coarse filament still needs bands when the grid is anchored to a smaller nozzle.
    const double reference_nozzle = layer_grid_nozzle_diameter(m_full_print_config);
    if (reference_nozzle <= EPSILON)
        return false;
    return std::any_of(filaments.begin(), filaments.end(), [&](unsigned int filament_id) {
        return nozzle_diameter_for_filament(m_config, int(filament_id) + 1, false) > reference_nozzle + EPSILON;
    });
}

double Print::max_allowed_layer_height() const
{
    double nozzle_diameter_max = 0.;
    for (unsigned int extruder_id : this->extruders())
        nozzle_diameter_max = std::max(nozzle_diameter_max, m_config.multi_nozzle_diameter_mode.value ?
            double(nozzle_diameter_for_filament(m_config, extruder_id + 1)) : m_config.nozzle_diameter.get_at(extruder_id));
    return nozzle_diameter_max;
}

std::vector<ObjectID> Print::print_object_ids() const
{
    std::vector<ObjectID> out;
    // Reserve one more for the caller to append the ID of the Print itself.
    out.reserve(m_objects.size() + 1);
    for (const PrintObject *print_object : m_objects)
        out.emplace_back(print_object->id());
    return out;
}

bool Print::has_infinite_skirt() const
{
    // Belt printer: no skirt support.
    if (m_config.belt_printer.value)
        return false;
    // Orca: unclear why (m_config.ooze_prevention && this->extruders().size() > 1) logic is here, removed.
    // return (m_config.draft_shield == dsEnabled && m_config.skirt_loops > 0) || (m_config.ooze_prevention && this->extruders().size() > 1);

    return (m_config.draft_shield == dsEnabled && m_config.skirt_loops > 0);
}

bool Print::has_skirt() const
{
    // Belt printer: no skirt support.
    if (m_config.belt_printer.value)
        return false;
    return (m_config.skirt_height > 0);
}

bool Print::has_brim() const
{
    return std::any_of(m_objects.begin(), m_objects.end(), [](PrintObject *object) { return object->has_brim(); });
}

bool Print::has_tilted_belt() const
{
    if (! m_config.belt_printer.value)
        return false;
    // A Z rotation leaves the belt floor flat (BeltTransform forces shear = 0) and no
    // rotation at all means the machine is geometrically a flat bed.
    const BeltRotationAxis axis = m_config.belt_slice_rotation.value;
    if (axis != BeltRotationAxis::X && axis != BeltRotationAxis::Y)
        return false;
    const double tilt = std::abs(m_config.belt_slice_rotation_angle.value);
    return tilt >= BELT_BRIM_MIN_TILT_DEG && tilt <= BELT_BRIM_MAX_TILT_DEG;
}

bool Print::has_belt_brim() const
{
    return std::any_of(m_objects.begin(), m_objects.end(), [](PrintObject *object) { return object->has_belt_brim(); });
}

//BBS
std::vector<size_t> Print::layers_sorted_for_object(float start, float end, std::vector<LayerPtrs> &layers_of_objects, std::vector<BoundingBox> &boundingBox_for_objects, VecOfPoints &objects_instances_shift)
{
    std::vector<size_t> idx_of_object_sorted;
    size_t              idx = 0;
    for (const auto &object : m_objects) {
        idx_of_object_sorted.push_back(idx++);
        object->get_certain_layers(start, end, layers_of_objects, boundingBox_for_objects);
    }
    std::sort(idx_of_object_sorted.begin(), idx_of_object_sorted.end(),
              [boundingBox_for_objects](auto left, auto right) { return boundingBox_for_objects[left].area() > boundingBox_for_objects[right].area(); });

    objects_instances_shift.clear();
    objects_instances_shift.reserve(m_objects.size());
    for (const auto& object : m_objects)
        objects_instances_shift.emplace_back(object->get_instances_shift_without_plate_offset());

    return idx_of_object_sorted;
};

StringObjectException Print::sequential_print_clearance_valid(const Print &print, Polygons *polygons, std::vector<std::pair<Polygon, float>>* height_polygons, StringObjectException *warning)
{
    StringObjectException single_object_exception;
    const auto& print_config = print.config();
    const Vec3d print_origin = print.get_plate_origin();
    const std::vector<std::vector<BedExcludeRegion>> exclusion_volumes = translated_bed_exclusion_volumes_by_extruder(print);

    struct print_instance_info
    {
        const PrintInstance *print_instance;
        BoundingBox    bounding_box;
        Polygon        hull_polygon;
        // Place of the instance in print.model()'s object and instance lists. Copies of one object get
        // one PrintObject per distinct transformation, so print.objects() does not list them in order.
        std::pair<int, int>  model_position;
        double               height; // top above the bed, raft included (PrintObject::print_z_max)
        float          object_skirt_offset;
        // Whether the instance reaches above extruder_clearance_height_to_rod, and the Y extent of it
        // the rod can hit while a later instance prints (see above_rod_y_range).
        bool                 has_above_rod = false;
        coord_t              rod_min_y     = 0;
        coord_t              rod_max_y     = 0;
    };
    // ORCA: Y extent of an instance's geometry above the rod height, in the same coordinates as the
    // bounding boxes below. Conservative: any triangle with a vertex above the rod contributes all
    // three of its vertices. Modifiers, blockers and negative volumes are not printed and are skipped.
    const double rod_height = print.config().extruder_clearance_height_to_rod.value;
    // A skirt is a wall around the whole footprint: a draft shield as tall as the object, otherwise
    // skirt_height layers tall. Once it can reach the rod, the rod can hit the whole footprint, not just
    // the geometry above the rod. A max_layer_height of 0 means 0.75 x nozzle diameter, as in Slicing.cpp.
    double max_layer_height = 0.;
    for (size_t i = 0; i < print.config().nozzle_diameter.size(); ++i) {
        const double h = print.config().max_layer_height.get_at(i);
        max_layer_height = std::max(max_layer_height, h > 0. ? h : 0.75 * print.config().nozzle_diameter.get_at(i));
    }
    const bool skirt_reaches_rod = print.has_infinite_skirt() ||
        (print.config().skirt_loops > 0 && print.config().skirt_height * max_layer_height > rod_height);
    auto above_rod_y_range = [rod_height](const PrintInstance &instance, coord_t &min_y, coord_t &max_y) -> bool {
        // Skip the mesh walk for the common case of an object whose top, raft included, doesn't reach the rod.
        if (instance.print_object->print_z_max() <= scale_(rod_height))
            return false;
        // Mesh Z this far below the rod prints above it once the raft lifts the object.
        const double rod_z = rod_height - instance.print_object->slicing_parameters().object_print_z_min;
        double ymin = std::numeric_limits<double>::max();
        double ymax = std::numeric_limits<double>::lowest();
        bool   any  = false;
        const Transform3d inst_trafo = instance.model_instance->get_transformation().get_matrix();
        for (const ModelVolume *volume : instance.print_object->model_object()->volumes) {
            if (!volume->is_model_part())
                continue;
            const Transform3d           trafo = inst_trafo * volume->get_transformation().get_matrix();
            const indexed_triangle_set &its   = volume->mesh().its;
            std::vector<double> ys(its.vertices.size()), zs(its.vertices.size());
            for (size_t i = 0; i < its.vertices.size(); ++i) {
                const Vec3d p = trafo * its.vertices[i].cast<double>();
                ys[i] = p.y();
                zs[i] = p.z();
            }
            for (const auto &f : its.indices) {
                if (zs[f(0)] <= rod_z && zs[f(1)] <= rod_z && zs[f(2)] <= rod_z)
                    continue;
                for (int j = 0; j < 3; ++j) {
                    ymin = std::min(ymin, ys[f(j)]);
                    ymax = std::max(ymax, ys[f(j)]);
                }
                any = true;
            }
        }
        if (any) {
            min_y = scaled<coord_t>(ymin);
            max_y = scaled<coord_t>(ymax);
        }
        return any;
    };
    // Place of an instance in print.model()'s object and instance lists, which is the order the user
    // sees in the object list. print.objects() groups the copies of one object by transformation, so
    // it cannot be used for this.
    auto model_position_of = [](const Model &model, const ModelInstance *instance) {
        const ModelObject *object = instance->get_object();
        int object_index = -1;
        for (int index = 0; index < int(model.objects.size()); index++)
            if (model.objects[index] == object) {
                object_index = index;
                break;
            }
        int instance_index = -1;
        for (int index = 0; index < int(object->instances.size()); index++)
            if (object->instances[index] == instance) {
                instance_index = index;
                break;
            }
        return std::make_pair(object_index, instance_index);
    };

    float object_skirt_offset = print.object_skirt_offset();
    std::vector<struct print_instance_info> print_instance_with_bounding_box;
    {
        // sequential_print_horizontal_clearance_valid
        Polygons convex_hulls_other;
        if (polygons != nullptr)
            polygons->clear();
        std::vector<size_t> intersecting_idxs;

        for (const PrintObject *print_object : print.objects()) {
            assert(! print_object->model_object()->instances.empty());
            assert(! print_object->instances().empty());
            
            // Orca: check convex hull intersection for each instance individually to handle rotation/offset differences correctly
            // Now we check that no instance of convex_hull intersects any of the previously checked object instances.
            for (const PrintInstance &instance : print_object->instances()) {
                Polygon convex_hull0 = print_object->model_object()->convex_hull_2d(Geometry::assemble_transform(
                            { 0.0, 0.0, instance.model_instance->get_offset().z() }, instance.model_instance->get_rotation(), instance.model_instance->get_scaling_factor(), instance.model_instance->get_mirror()));

                // Shrink the extruder_clearance_radius a tiny bit, so that if the object arrangement algorithm placed the objects
                // exactly by satisfying the extruder_clearance_radius, this test will not trigger collision.
                object_skirt_offset = print.object_skirt_offset(&convex_hull0, &print_object->config());
                float obj_distance  = print.is_all_objects_are_short() ? scale_(std::max(float(MAX_OUTER_NOZZLE_DIAMETER), object_skirt_offset)/2 - 0.1) : scale_(0.5 * print.config().extruder_clearance_radius.value + object_skirt_offset - 0.1);

                Polygon convex_hull_no_offset = convex_hull0, convex_hull;
                auto tmp = offset(convex_hull_no_offset, obj_distance, jtRound, scale_(0.1));
                if (!tmp.empty()) { // tmp may be empty due to clipper's bug, see STUDIO-2452
                    convex_hull = tmp.front();
                    // instance.shift is a position of a centered object, while model object may not be centered.
                    // Convert the shift from the PrintObject's coordinates into ModelObject's coordinates by removing the centering offset.
                    convex_hull.translate(instance.shift - print_object->center_offset());
                }
                const std::optional<BedExclusionCollision> exclusion_collision = colliding_bed_exclusion(
                    print, *print_object, *instance.model_instance, exclusion_volumes);
                if (exclusion_collision.has_value()) {
                    const std::string collision_message = !exclusion_collision->collision_volume ?
                        (boost::format(L("%1% is too close to exclusion area. There may be collisions when printing.")) % instance.model_instance->get_object()->name).str() :
                        is_auto_filament_map_mode(print.get_filament_map_mode()) && print.filament_map_assigns_tools() ?
                            // TRN %1% is the object name.
                            (boost::format(L("%1% intersects collision volumes for every available extruder.")) % instance.model_instance->get_object()->name).str() :
                            // TRN %1% is the object name, %2% the extruder number counted from 1.
                            (boost::format(L("%1% intersects a collision volume for extruder %2%.")) % instance.model_instance->get_object()->name % (exclusion_collision->extruder_id + 1)).str();
                    if (single_object_exception.string.empty()) {
                        single_object_exception.string = collision_message;
                        // single_object_exception.object = instance.model_instance->get_object();
                        //ORCA: Pass ModelInstance instead of ModelObject
                        single_object_exception.object = instance.model_instance;
                    }
                    else {
                        single_object_exception.string += "\n" + collision_message;
                        single_object_exception.object = nullptr;
                    }
                }

                // if output needed, collect indices (inside convex_hulls_other) of intersecting hulls
                for (size_t i = 0; i < convex_hulls_other.size(); ++i) {
                    if (! intersection(convex_hulls_other[i], convex_hull).empty()) {
                        bool has_exception = false;
                        if (single_object_exception.string.empty()) {
                            single_object_exception.string = (boost::format(L("%1% is too close to others, and collisions may be caused.")) %instance.model_instance->get_object()->name).str();
                            // single_object_exception.object = instance.model_instance->get_object();
                            //ORCA: Pass ModelInstance instead of ModelObject for better selection
                            single_object_exception.object = instance.model_instance;
                            has_exception                  = true;
                        }
                        else {
                            single_object_exception.string += "\n"+(boost::format(L("%1% is too close to others, and collisions may be caused.")) %instance.model_instance->get_object()->name).str();
                            // single_object_exception.object = nullptr; 
                            // ORCA: Keep the first object so jump works
                            // has_exception                  = true;
                            has_exception                  = true;
                        }

                        if (polygons) {
                            intersecting_idxs.emplace_back(i);
                            intersecting_idxs.emplace_back(convex_hulls_other.size());
                        }

                        if (has_exception) break;
                    }
                }
                struct print_instance_info print_info {&instance, convex_hull.bounding_box(), convex_hull};
                print_info.height = instance.print_object->print_z_max();
                print_info.model_position = model_position_of(print.model(), instance.model_instance);
                print_info.object_skirt_offset = object_skirt_offset;
                print_info.has_above_rod = above_rod_y_range(instance, print_info.rod_min_y, print_info.rod_max_y);
                const BoundingBox footprint = print_info.bounding_box.inflated(-scale_(0.5 * print.config().extruder_clearance_radius.value + object_skirt_offset));
                if (print_info.has_above_rod && !skirt_reaches_rod) {
                    // The other instance's footprint is grown by half of extruder_clearance_radius, but the rod
                    // can reach as far as extruder_clearance_dist_to_rod: widen this range by the difference, then
                    // shrink it by the same 0.1 mm tolerance the footprint test uses. Never past the footprint
                    // itself, so plates that pass the footprint test still validate.
                    const coord_t extra = scaled<coord_t>(std::max(0., print.config().extruder_clearance_dist_to_rod.value - 0.5 * print.config().extruder_clearance_radius.value));
                    print_info.rod_min_y = std::max(print_info.rod_min_y + scaled<coord_t>(0.1) - extra, footprint.min.y());
                    print_info.rod_max_y = std::min(print_info.rod_max_y - scaled<coord_t>(0.1) + extra, footprint.max.y());
                } else {
                    // Below the rod, or with a skirt that reaches it, test the footprint as before. On printers whose
                    // lid clearance is lower than the rod's, overlapping a later instance is what lets an
                    // object below the rod use the rod height instead of the lid height.
                    print_info.rod_min_y = footprint.min.y();
                    print_info.rod_max_y = footprint.max.y();
                }
                print_instance_with_bounding_box.push_back(std::move(print_info));
                convex_hulls_other.emplace_back(std::move(convex_hull));
            }
        }
        if (!intersecting_idxs.empty()) {
            // use collected indices (inside convex_hulls_other) to update output
            std::sort(intersecting_idxs.begin(), intersecting_idxs.end());
            intersecting_idxs.erase(std::unique(intersecting_idxs.begin(), intersecting_idxs.end()), intersecting_idxs.end());
            for (size_t i : intersecting_idxs) {
                polygons->emplace_back(std::move(convex_hulls_other[i]));
            }
        }
    }

    // calc sort order
    double hc1              = scale_(print.config().extruder_clearance_height_to_lid); // height to lid
    double hc2              = scale_(print.config().extruder_clearance_height_to_rod); // height to rod
    double printable_height = scale_(print.config().printable_height);

    // Print each instance that reaches above hc2 after every instance that overlaps that part of it in Y, keeping list
    // order where possible. With no valid order, keep the list order so the check below reports the collision.
    {
        const size_t n = print_instance_with_bounding_box.size();

        // Order by place in the model's object and instance lists. Copies of one object share an object
        // index, and print.objects() lists them grouped by transformation, so the instance index is what
        // keeps them in their list order. No key repeats, so the sort does not depend on being stable.
        std::vector<size_t> fallback_order(n);
        for (size_t i = 0; i < n; ++i) fallback_order[i] = i;
        std::sort(fallback_order.begin(), fallback_order.end(), [&](size_t l, size_t r) {
            return print_instance_with_bounding_box[l].model_position < print_instance_with_bounding_box[r].model_position;
        });

        std::vector<size_t> list_position(n);
        for (size_t k = 0; k < n; ++k)
            list_position[fallback_order[k]] = k;
        auto by_list_position = [&list_position](size_t l, size_t r) { return list_position[l] < list_position[r]; };

        // Mirrors the vertical-clearance check below: the part of the potentially-too-tall instance
        // the rod can hit (see rod_min_y) is tested against the other instance's inflated footprint,
        // i.e. everywhere the nozzle can be while that instance prints.
        auto overlaps_in_y = [&](size_t tall_idx, size_t other_idx) {
            const auto &A = print_instance_with_bounding_box[tall_idx];
            if (!A.has_above_rod)
                return false;
            auto &bbB = print_instance_with_bounding_box[other_idx].bounding_box;
            auto  inter_min = std::max(A.rod_min_y, bbB.min.y());
            auto  inter_max = std::min(A.rod_max_y, bbB.max.y());
            return inter_max - inter_min > 0;
        };

        std::vector<size_t> must_be_last;
        for (size_t i = 0; i < n; ++i)
            if (print_instance_with_bounding_box[i].height > hc1)
                must_be_last.push_back(i);

        bool solved = false;
        std::vector<size_t> solved_order;

        if (must_be_last.size() <= 1) {
            size_t last_idx = must_be_last.empty() ? size_t(-1) : must_be_last.front();

            // Edge b -> a means "b must be scheduled before a".
            std::vector<std::vector<size_t>> adj(n);
            std::vector<int> indegree(n, 0);
            bool infeasible = false;
            for (size_t a = 0; a < n && !infeasible; ++a) {
                if (a == last_idx) continue;
                if (!print_instance_with_bounding_box[a].has_above_rod) continue; // nothing reaches the rod: no constraint
                for (size_t b = 0; b < n; ++b) {
                    if (b == a) continue;
                    if (!overlaps_in_y(a, b)) continue;
                    if (b == last_idx) {
                        // 'a' can't tolerate the last-placed instance printing after it while
                        // overlapping it, and the last instance can't be moved earlier by
                        // definition (nothing else may be scheduled after it) -> unsolvable.
                        infeasible = true;
                        break;
                    }
                    adj[b].push_back(a);
                    indegree[a]++;
                }
            }

            if (!infeasible) {
                // Kahn's algorithm; ties are broken by place in the list so the result is
                // the minimal perturbation of the incoming order, not an arbitrary one.
                std::vector<size_t> ready;
                for (size_t i = 0; i < n; ++i)
                    if (i != last_idx && indegree[i] == 0)
                        ready.push_back(i);
                std::sort(ready.begin(), ready.end(), by_list_position);

                std::vector<size_t> order;
                order.reserve(n);
                while (!ready.empty()) {
                    size_t cur = ready.front();
                    ready.erase(ready.begin());
                    order.push_back(cur);
                    for (size_t nxt : adj[cur]) {
                        if (--indegree[nxt] == 0) {
                            auto pos = std::upper_bound(ready.begin(), ready.end(), nxt, by_list_position);
                            ready.insert(pos, nxt);
                        }
                    }
                }

                if (last_idx != size_t(-1))
                    order.push_back(last_idx);

                if (order.size() == n) {
                    solved = true;
                    solved_order = std::move(order);
                }
                // else: a cycle among mutually Y-overlapping, over-hc2 instances -> genuinely
                // unsolvable; fall through to the fallback order below.
            }
        }
        // else: more than one instance requires the single "last" slot -> genuinely unsolvable.

        // In By Object mode the object list is the print order the user set, so say when the print
        // differs from it, naming the instances held back to clear the rod: those printed later than
        // their place in the list. The first of them is the jump target.
        if (warning != nullptr && solved && solved_order != fallback_order) {
            for (size_t k = 0; k < n; ++k) {
                if (k <= list_position[solved_order[k]])
                    continue;
                const ModelInstance *held_back = print_instance_with_bounding_box[solved_order[k]].print_instance->model_instance;
                const std::string    line      = (boost::format(L("%1% is printed later than its place in the object list, to avoid a collision.")) % held_back->get_object()->name).str();
                if (warning->string.empty()) {
                    warning->string = line;
                    // ORCA: Pass ModelInstance instead of ModelObject, so the notification can jump to it
                    warning->object = held_back;
                } else
                    warning->string += "\n" + line;
            }
            warning->is_warning = true;
        }

        {
            std::vector<print_instance_info> reordered;
            reordered.reserve(n);
            for (size_t idx : (solved ? solved_order : fallback_order))
                reordered.emplace_back(print_instance_with_bounding_box[idx]);
            print_instance_with_bounding_box = std::move(reordered);
        }

        for (auto &inst : print_instance_with_bounding_box)
            BOOST_LOG_TRIVIAL(debug) << "after sequential-print ordering, print_instance "
                                     << inst.print_instance->model_instance->get_object()->name
                                     << ", model_position: " << inst.model_position.first << "/" << inst.model_position.second
                                     << ", height: " << inst.height
                                     << (solved ? " [reordered for clearance]" : " [object-list order]");
    }
    // sequential_print_vertical_clearance_valid
    {
        // if objects are not overlapped on y-axis, they will not collide even if they are taller than extruder_clearance_height_to_rod
        int print_instance_count = print_instance_with_bounding_box.size();
        std::map<const PrintInstance*, std::pair<Polygon, float>> too_tall_instances;
        for (int k = 0; k < print_instance_count; k++)
        {
            auto inst = print_instance_with_bounding_box[k].print_instance;
            // 只需要考虑喷嘴到滑杆的偏移量，这个比整个工具头的碰撞半径要小得多
            // Only the offset from the nozzle to the slide bar needs to be considered, which is much smaller than the collision radius of the entire tool head.
            // ORCA: test only the part of this instance the rod can hit (see rod_min_y).
            const auto &info_k = print_instance_with_bounding_box[k];
            const coord_t iy1 = info_k.rod_min_y;
            const coord_t iy2 = info_k.rod_max_y;
            (const_cast<ModelInstance*>(inst->model_instance))->arrange_order = k+1;
            double height = (k == (print_instance_count - 1))?printable_height:hc1;

            for (int i = k+1; i < print_instance_count; i++)
            {
                auto& p = print_instance_with_bounding_box[i].print_instance;
                auto bbox2 = print_instance_with_bounding_box[i].bounding_box;
                auto py1 = bbox2.min.y();
                auto py2 = bbox2.max.y();
                auto inter_min = std::max(iy1, py1); // min y of intersection
                auto inter_max = std::min(iy2, py2); // max y of intersection. length=max_y-min_y>0 means intersection exists
                if (inter_max - inter_min > 0) {
                    height = hc2;
                    break;
                }
            }
            if (height < info_k.height)
                too_tall_instances[inst] = std::make_pair(print_instance_with_bounding_box[k].hull_polygon, unscaled<double>(height));
        }

        if (too_tall_instances.size() > 0) {
            //return {, inst->model_instance->get_object()};
            for (auto& iter: too_tall_instances) {
                if (single_object_exception.string.empty()) {
                    single_object_exception.string = (boost::format(L("%1% is too tall, and collisions will be caused.")) %iter.first->model_instance->get_object()->name).str();
                    single_object_exception.object = iter.first->model_instance->get_object();
                }
                else {
                    single_object_exception.string += "\n" + (boost::format(L("%1% is too tall, and collisions will be caused.")) %iter.first->model_instance->get_object()->name).str();
                    single_object_exception.object = nullptr;
                }
                if (height_polygons)
                    height_polygons->emplace_back(std::move(iter.second));
            }
        }
    }

    return single_object_exception;
}

// ---------------------------------------------------------------------------------------------
// Clearance rule for a prime tower compacted by wipe_tower_no_sparse_layers.
// Ported from BambuStudio and adapted to Orca's printer config: Orca has no
// prime_tower_lift_height (z_hop alone bounds the spiral), spells the toolhead radius
// extruder_clearance_radius, and derives the spiral slope from the per-filament travel_slope instead
// of one global constant.
// ---------------------------------------------------------------------------------------------

double compacted_tower_footprint_padding(const PrintConfig &config, double brim_width)
{
    // The brim is deposited material like any other and reaches past the wall on the first layer, so
    // the sweeping rod has to clear it too.
    //
    // On top of it, two effects make a nominal outline fall short of the printed tower on its low
    // corner even though it overshoots by millimetres on the high one: WipeTower re-centres the tower
    // by rib_offset once its first-layer wall is known, and the precise check hulls extrusion centre
    // lines, so the deposited material reaches half a line width further still. Allowing a line width
    // per side covers both, which is what keeps an estimated footprint enclosing the real one and the
    // pre-slice check stricter than the precise one.
    //
    // The diagonal side scrape prints nothing, but it does take the nozzle outside the wall, so it
    // enlarges the space the tower needs just like the brim does.
    return std::max(0., brim_width) + 2. * config.nozzle_diameter.get_at(0) + prime_tower_side_scrape_margin(config);
}

Polygons compacted_wipe_tower_rings(const CompactedTowerZone &zone, bool any_body_tier)
{
    Polygons rings = zone.grown_nozzle;
    if (any_body_tier)
        append(rings, zone.grown_body);
    return rings;
}

CompactedTowerZone compacted_wipe_tower_zone(const PrintConfig &config, const Polygon &tower_footprint)
{
    CompactedTowerZone zone;
    if (tower_footprint.points.empty())
        return zone;

    // Spiral Z-hop at wipe-tower entry (the G3 Z I J that GCodeWriter emits for a SpiralLift) starts on
    // the tower outline at a low Z. The spiral centre sits one radius away from the start point, so the
    // circle reaches 2 * radius beyond the outline. radius = lift / (2*pi*atan(travel_slope)) is the
    // same formula GCodeWriter uses; both are per filament, so take the widest any filament can make.
    double spiral_reach = 0.;
    for (size_t i = 0; i < config.z_hop.size(); ++i) {
        const double lift = std::min(double(config.z_hop.get_at(i)), 5.);
        if (lift < EPSILON)
            continue;
        const double slope = i < config.travel_slope.size() ? double(config.travel_slope.get_at(i)) : 0.;
        if (slope < EPSILON)
            continue;
        spiral_reach = std::max(spiral_reach, 2. * lift / (2. * PI * std::atan(slope)));
    }

    // Working footprint = outline grown by the spiral envelope. All later clearance tests use this, so
    // a travel that leaves the deposited wall at low Z is still treated as part of the tower.
    zone.hull = tower_footprint;
    if (spiral_reach > EPSILON) {
        const Polygons grown = offset(tower_footprint, float(scale_(spiral_reach)), jtRound, scale_(0.1));
        if (! grown.empty())
            zone.hull = Geometry::convex_hull(grown);
    }

    // The rod sweeps the whole X axis, so its keep-out band is the tower's Y span widened by half
    // the nozzle-to-rod offset per side (the instance carries the other half). Orca's sequential
    // check has no such margin, having had no option to read it from until now.
    zone.bbox_rod = zone.hull.bounding_box();
    zone.bbox_rod.offset(scale_(config.extruder_clearance_dist_to_rod.value * 0.5));

    // Horizontal clearance, mirroring the sequential print check down to how the distance is split:
    // there each of the two object hulls grows by half of extruder_clearance_radius, so the two
    // outlines touch exactly when the objects are the full radius apart. Splitting it the same way
    // here (half on the tower, half on the instance in compacted_wipe_tower_clearance) states the
    // same criterion, and it is what lets the plater draw both outlines: they meet at the instant the
    // check trips, instead of one of them being already buried inside the other. The smaller
    // MAX_OUTER_NOZZLE_DIAMETER tier is the bare nozzle cone, the only part narrow enough to sit
    // beside an object rising less than nozzle_height. The 0.2 mm shaved off is the same rounding
    // slack the sequential check applies, 0.1 mm per side. Both rings are built here; which one a
    // given object is measured against depends on its own height and is decided in
    // compacted_wipe_tower_clearance().
    zone.body_radius  = config.extruder_clearance_radius.value;
    zone.grown_body   = offset(zone.hull, float(scale_(compacted_tower_half_clearance(zone.body_radius))), jtRound, scale_(0.1));
    zone.grown_nozzle = offset(zone.hull, float(scale_(compacted_tower_half_clearance(MAX_OUTER_NOZZLE_DIAMETER))), jtRound, scale_(0.1));
    return zone;
}

CompactedTowerClearance compacted_wipe_tower_clearance(const PrintConfig &config, const CompactedTowerZone &zone,
                                                      const Polygon &inst_hull, double object_rise)
{
    BoundingBox inst_bbox = inst_hull.bounding_box();
    inst_bbox.offset(scale_(config.extruder_clearance_dist_to_rod.value * 0.5));

    // Only the Y span matters for the rod: it spans the whole X axis, so an object sharing the tower's
    // Y band passes under it however far apart the two are in X.
    const bool overlaps_in_y = std::min(inst_bbox.max.y(), zone.bbox_rod.max.y()) - std::max(inst_bbox.min.y(), zone.bbox_rod.min.y()) > 0;

    CompactedTowerClearance result;
    result.far_clearance = overlaps_in_y ? config.extruder_clearance_height_to_rod.value : config.extruder_clearance_height_to_lid.value;

    // The rod and the lid are the only obstacles once the object stands far enough away. Closer than
    // the toolhead radius it is the head body itself that hits the object, and it does so as soon as
    // the object rises past the nozzle cone, which is far below the rod.
    // The instance carries the other half of each clearance, the tower rings already hold the first
    // half; see compacted_wipe_tower_zone(). Both halves are needed for the verdict to mean
    // "a full radius apart", and drawing what is tested is what keeps the plater honest.
    //
    // Which tier applies is a property of this object alone: the head body sits above the nozzle cone,
    // so it cannot reach an object that stays below nozzle_height however close it stands, and however
    // tall the rest of the plate is.
    const bool object_is_short = object_rise <= double(config.nozzle_height.value) + EPSILON;
    result.body_clearance      = object_is_short ? double(MAX_OUTER_NOZZLE_DIAMETER) : zone.body_radius;

    const Polygons inst_near_nozzle = offset(inst_hull, float(scale_(compacted_tower_half_clearance(MAX_OUTER_NOZZLE_DIAMETER))), jtRound, scale_(0.1));
    const bool     near_nozzle      = ! intersection(zone.grown_nozzle, inst_near_nozzle).empty();
    result.near_body                = false;
    result.near_nozzle              = near_nozzle;
    if (! object_is_short) {
        const Polygons inst_near_body = offset(inst_hull, float(scale_(compacted_tower_half_clearance(zone.body_radius))), jtRound, scale_(0.1));
        result.near_body              = ! intersection(zone.grown_body, inst_near_body).empty();
    }

    result.allowed_rise = result.far_clearance;
    if (near_nozzle)
        result.allowed_rise = 0.;
    else if (result.near_body)
        result.allowed_rise = std::min(result.far_clearance, double(config.nozzle_height.value));
    return result;
}

Polygon compacted_wipe_tower_offender_outline(const Polygon &inst_hull, double body_clearance)
{
    // Exactly the half-clearance the check grew this instance by, so the halo drawn around an object is
    // the very outline that was tested against the tower ring of the same tier. Passing the clearance
    // the object was actually judged on keeps a short object from being drawn with the wide ring it is
    // not subject to.
    const Polygons grown = offset(inst_hull, float(scale_(compacted_tower_half_clearance(body_clearance))), jtRound, scale_(0.1));
    return grown.empty() ? inst_hull : grown.front();
}

// Shared user-facing message for every compacted-tower clearance failure. Height-limit and too-close
// are the same class of layout violation under "No sparse layers", so they share one wording.
static std::string compacted_wipe_tower_clearance_error()
{
    return L("The relative position of the model and the prime tower does not meet the requirements of the \"No sparse layers\" feature. Please adjust their relative positions, lower the model height, or turn off \"No sparse layers\".");
}

// Convex hull of one print instance in bed coordinates, the same outline both compacted tower checks
// compare against the tower.
static Polygon compacted_tower_print_instance_hull(const PrintObject &object, const PrintInstance &instance)
{
    Points pts;
    for (const ModelVolume *v : object.model_object()->volumes) {
        if (! v->is_model_part())
            continue;
        Polygon hull = v->get_convex_hull_2d(Geometry::assemble_transform(Vec3d::Zero(), instance.model_instance->get_rotation(),
                                                                          instance.model_instance->get_scaling_factor(), instance.model_instance->get_mirror()));
        hull.translate(instance.shift - object.center_offset());
        append(pts, hull.points);
    }
    return pts.empty() ? Polygon() : Geometry::convex_hull(pts);
}

// Footprint the compacted prime tower is expected to occupy on the plate, in bed coordinates.
// Before psWipeTower has run there is no tower geometry at all, so this falls back to the same
// estimate the plater builds its preview box from. Answering while the user is still arranging the
// plate is the whole point of the pre-slice check, and an estimate is all that can be had then.
static Polygon estimated_wipe_tower_footprint(const Print &print)
{
    const PrintConfig &config        = print.config();
    const size_t       filaments_cnt = print.extruders().size();
    if (filaments_cnt == 0)
        return Polygon();

    const WipeTowerData &wtd = print.wipe_tower_data(filaments_cnt);

    double width, depth, brim;
    Vec2d  local_min;
    if (wtd.bbx.size().x() > EPSILON && wtd.bbx.size().y() > EPSILON) {
        // The tower has already been generated once, so use its real box (brim included) instead of
        // re-estimating. Same frame first_layer_wipe_tower_corners() works in.
        width     = wtd.bbx.size().x();
        depth     = wtd.bbx.size().y();
        local_min = wtd.bbx.min + wtd.rib_offset.cast<double>();
        brim      = 0.;
    } else {
        depth = wtd.depth;
        if (depth < EPSILON)
            return Polygon();
        // PartPlate::estimate_wipe_tower_size() squares the rib tower off and the preview box the user
        // drags around is built from that, so match it here rather than keeping the nominal width.
        width     = config.wipe_tower_wall_type.value == WipeTowerWallType::wtwRib ? depth : double(config.prime_tower_width.value);
        local_min = Vec2d::Zero();
        brim      = double(wtd.brim_width);
    }

    const double padding = compacted_tower_footprint_padding(config, brim);
    local_min -= Vec2d(padding, padding);
    width += 2. * padding;
    depth += 2. * padding;

    const Eigen::Rotation2Dd rot(Geometry::deg2rad(config.wipe_tower_rotation_angle.value));
    const Vec2d              translate(config.wipe_tower_x.get_at(print.get_plate_index()) + print.get_plate_origin()(0),
                                       config.wipe_tower_y.get_at(print.get_plate_index()) + print.get_plate_origin()(1));

    Polygon footprint;
    for (const Vec2d &corner : { local_min,
                                 Vec2d(local_min.x() + width, local_min.y()),
                                 Vec2d(local_min.x() + width, local_min.y() + depth),
                                 Vec2d(local_min.x(),         local_min.y() + depth) }) {
        const Vec2d p = rot * corner + translate;
        footprint.points.emplace_back(scale_(p.x()), scale_(p.y()));
    }
    return footprint;
}

// Pre-slice counterpart of validate_compacted_wipe_tower_clearance(). It applies the same clearance
// rule to the objects near the toolhead, but to an estimated tower footprint instead of the real
// tool-change extrusions, which is what lets it run from Print::validate() before anything has been
// sliced. Reporting through polygons / height_polygons rather than by throwing is what puts the
// collision area and the height limit plane on the plater, exactly the way sequential printing does it.
StringObjectException Print::compacted_wipe_tower_clearance_valid(const Print &print, Polygons *polygons, std::vector<std::pair<Polygon, float>> *height_polygons)
{
    const PrintConfig &config = print.config();
    // Orca: when only the support could change filaments, whether there is a tower at all is left to
    // validate_compacted_wipe_tower_clearance(), once slicing has told.
    if (! wipe_tower_sparse_layers_skipped(config) || config.print_sequence != PrintSequence::ByLayer || ! print.wipe_tower_certain_before_slicing())
        return {};

    const CompactedTowerZone zone = compacted_wipe_tower_zone(config, estimated_wipe_tower_footprint(print));
    if (zone.empty())
        return {};

    StringObjectException exception;
    Polygons              offenders;
    bool                  body_tier_used = false;
    for (const PrintObject *object : print.objects()) {
        const double object_top = unscaled<double>(object->print_z_max());
        for (const PrintInstance &instance : object->instances()) {
            const Polygon inst_hull = compacted_tower_print_instance_hull(*object, instance);
            if (inst_hull.points.empty())
                continue;
            const CompactedTowerClearance clearance = compacted_wipe_tower_clearance(config, zone, inst_hull, object_top);
            // Orca: away from the toolhead only the rod and the lid limit an object, and whether it reaches
            // them depends on how far the compacted tower has grown by each tool change, which only slicing
            // tells. Measured from the plate, any object taller than the lid clearance was refused wherever
            // it stood. validate_compacted_wipe_tower_clearance() judges those against the real tower.
            if (! clearance.near_nozzle && ! clearance.near_body)
                continue;
            // Orca: closer, the rise is measured from the plate, the tower base being unknown before slicing,
            // which errs strict. Next to the nozzle an object may not rise at all, and within the toolhead
            // radius it is taller than nozzle_height, the most it may rise there, so either way it is refused.
            body_tier_used = body_tier_used || compacted_tower_body_tier(clearance);

            // Height-limit and too-close cases share one user-facing message: both mean the layout
            // violates the "No sparse layers" clearance rule, and the remedies are the same.
            const std::string msg = compacted_wipe_tower_clearance_error();
            if (exception.string.empty()) {
                exception.string = msg;
                exception.object = instance.model_instance;
            } else {
                // Same wording for every offender; keep a single copy and drop the object pointer.
                exception.object = nullptr;
            }
            const Polygon outline = compacted_wipe_tower_offender_outline(inst_hull, clearance.body_clearance);
            offenders.emplace_back(outline);
            if (height_polygons)
                height_polygons->emplace_back(outline, float(clearance.allowed_rise));
        }
    }

    // Draw the tower's keep-out ring alongside the offending objects, so the collision area reads as
    // "this object reaches into the space the toolhead needs around the tower" rather than as a lone
    // highlighted object. Emitted only on a real collision; the plater discards polygons otherwise.
    // Only the rings some object on this plate is actually measured against are drawn, so that a ring
    // and an object outline touching always means that object is over its limit.
    if (polygons && ! offenders.empty()) {
        append(*polygons, compacted_wipe_tower_rings(zone, body_tier_used));
        append(*polygons, offenders);
    }
    return exception;
}

// With wipe_tower_no_sparse_layers the tower only grows on layers that carry a real toolchange,
// so it ends up far below the object and the nozzle has to descend to it. While the nozzle sits
// down on the compacted tower the rod is at tower_z + extruder_clearance_height_to_rod, and it
// sweeps the tower's Y band across the whole X axis. Anything already printed above that line and
// sharing the band gets hit. Nearer than the toolhead radius the head body hits the object well before
// the rod does, which is the horizontal half of the same problem. The spiral Z-hop that opens a wipe-
// tower travel also leaves the extrusion outline at a low Z, so the footprint used here is the
// deposited hull grown by the spiral circle's maximum reach. This mirrors both clearance checks of
// sequential printing, except that the tower is revisited over and over, so every object is compared
// against it.
void Print::validate_compacted_wipe_tower_clearance() const
{
    const auto &tool_changes = m_wipe_tower_data.tool_changes;
    if (tool_changes.empty() || m_objects.empty() || m_config.print_sequence != PrintSequence::ByLayer)
        return;
    const bool independent_columns = std::any_of(tool_changes.begin(), tool_changes.end(), [](const auto &layer) {
        return std::any_of(layer.begin(), layer.end(), [](const auto &change) { return !change.segments.empty(); });
    });
    if (!independent_columns && !wipe_tower_sparse_layers_skipped(m_config))
        return;
    // A tool first used high on the model must fill its column's foundation.
    // Check that descent just like a visit to a compacted tower.
    std::vector<float> tower_z = compute_compacted_wipe_tower_z(tool_changes, float(m_config.z_offset.value));
    if (independent_columns)
        for (size_t layer = 0; layer < tool_changes.size(); ++layer) {
            tower_z[layer] = std::numeric_limits<float>::max();
            for (const auto &change : tool_changes[layer])
                for (const auto &segment : change.segments)
                    tower_z[layer] = std::min(tower_z[layer], segment.print_z + float(m_config.z_offset.value));
        }

    // Wipe tower footprint: build it from the ACTUAL tool-change extrusions rather than the nominal
    // width x depth rectangle returned by first_layer_wipe_tower_corners(). With a rib wall the printed
    // wall bulges past the nominal box and the first-layer brim reaches even further; the nominal box
    // (m_wipe_tower_data.bbx) undercounts that outermost extent by several millimetres, which is
    // exactly the extent that decides how close the sweeping rod comes to a neighbouring object. The
    // extrusion end-points are stored in the wipe-tower local frame, so we map them to the bed frame
    // with the same transform the G-code emitter applies. The two emitters differ in where rib_offset
    // enters: WipeTowerIntegration::append_tcr() (type 1) rotates the point and then adds the offset,
    // append_tcr2() (type 2) adds it before rotating. On a rotated rib-wall tower the two land several
    // millimetres apart, which is exactly the margin this check measures, so follow the emitter in use.
    const Eigen::Rotation2Dd wt_rot(Geometry::deg2rad(m_config.wipe_tower_rotation_angle.value));
    const Vec2d              wt_translate(m_config.wipe_tower_x.get_at(m_plate_index) + m_origin(0),
                                          m_config.wipe_tower_y.get_at(m_plate_index) + m_origin(1));
    const Vec2d              rib_off        = m_wipe_tower_data.rib_offset.cast<double>();
    const bool               rib_off_rotates = this->wipe_tower_type() == WipeTowerType::Type2;
    auto to_bed = [&wt_rot, &wt_translate, &rib_off, rib_off_rotates](const Vec2d &pt) {
        return rib_off_rotates ? Vec2d(wt_rot * (pt + rib_off) + wt_translate) : Vec2d(wt_rot * pt + wt_translate + rib_off);
    };

    Points tower_pts;
    for (const std::vector<WipeTower::ToolChangeResult> &layer : tool_changes) {
        if (layer.empty() || wipe_tower_layer_is_sparse(layer))
            continue;
        for (const WipeTower::ToolChangeResult &tcr : layer)
            for (size_t i = 0; i < tcr.extrusions.size(); ++i) {
                // A zero width marks a travel end-point. Keep it only when it opens a real extrusion, so
                // the hull covers the deposited material and nothing else; travels reach a bit further out
                // than the walls do.
                const WipeTower::Extrusion &e = tcr.extrusions[i];
                if (e.width == 0.f && (i + 1 == tcr.extrusions.size() || tcr.extrusions[i + 1].width == 0.f))
                    continue;
                const Vec2d p = to_bed(Vec2d(e.pos.x(), e.pos.y()));
                tower_pts.emplace_back(scale_(p.x()), scale_(p.y()));
            }
    }
    if (tower_pts.empty())
        return;

    // Travel end-points were dropped above because travels normally reach a bit further out than the
    // walls. The side scrape is the one travel that has to be accounted for: it descends alongside the
    // wall, so the nozzle really does occupy that ring at tower height. Grow the deposited hull by it.
    Polygon tower_hull = Geometry::convex_hull(tower_pts);
    if (const double side_scrape_margin = prime_tower_side_scrape_margin(m_config); side_scrape_margin > 0.) {
        const Polygons grown = offset(tower_hull, float(scaled(side_scrape_margin)));
        if (! grown.empty())
            tower_hull = grown.front();
    }
    const CompactedTowerZone zone = compacted_wipe_tower_zone(m_config, tower_hull);
    if (zone.empty())
        return;

    for (const PrintObject *object : m_objects) {
        const double object_top = unscaled<double>(object->print_z_max());
        for (const PrintInstance &instance : object->instances()) {
            const Polygon inst_hull = compacted_tower_print_instance_hull(*object, instance);
            if (inst_hull.points.empty())
                continue;

            // Report the worst layer rather than the first offending one, it is the one that explains the
            // collision best. The rise has to be known before the clearance: it is what selects the
            // horizontal tier, the nozzle cone being out of the head body's reach.
            double max_rise = 0.;
            for (size_t i = 0; i < tool_changes.size(); ++i) {
                if (tool_changes[i].empty() || wipe_tower_layer_is_sparse(tool_changes[i]))
                    continue;
                // Nothing above the current layer exists yet, so a tall object only counts up to it.
                const double rise = std::min(object_top, double(tool_changes[i].front().print_z)) - tower_z[i];
                if (rise > max_rise)
                    max_rise = rise;
            }

            const CompactedTowerClearance clearance = compacted_wipe_tower_clearance(m_config, zone, inst_hull, max_rise);
            if (max_rise <= clearance.allowed_rise + EPSILON)
                continue;
            // Same wording as compacted_wipe_tower_clearance_valid(): height-limit and too-close
            // share one message, since both are layout violations of "No sparse layers".
            throw Slic3r::SlicingError(compacted_wipe_tower_clearance_error());
        }
    }
}

//BBS
static StringObjectException layered_print_cleareance_valid(const Print &print, StringObjectException *warning)
{
    std::vector<const PrintInstance*> print_instances_ordered = sort_object_instances_by_model_order(print, true);
    if (print_instances_ordered.size() < 1)
        return {};

    const auto& print_config = print.config();
    const Vec3d print_origin = print.get_plate_origin();
    const std::vector<std::vector<BedExcludeRegion>> exclusion_volumes = translated_bed_exclusion_volumes_by_extruder(print);
    const Polygons prime_tower_exclude_polys = full_height_bed_exclusion_polygons(translated_bed_exclusion_volumes(print));

    Pointfs wrapping_detection_area = print_config.wrapping_exclude_area.values;
    Polygon wrapping_poly;
    for (size_t i = 0; i < wrapping_detection_area.size(); ++i) {
        auto pt = wrapping_detection_area[i];
        wrapping_poly.points.emplace_back(scale_(pt.x() + print_origin.x()), scale_(pt.y() + print_origin.y()));
    }

    Polygons convex_hulls_other;
    // Orca: check convex hull intersection for each instance individually
    for (auto& inst : print_instances_ordered) {
        Polygons current_instance_hulls;
        for (const ModelVolume *v : inst->print_object->model_object()->volumes) {
            if (!v->is_model_part()) continue;
            
            auto volume_hull = v->get_convex_hull_2d(Geometry::assemble_transform(Vec3d::Zero(), inst->model_instance->get_rotation(),
                                                                                  inst->model_instance->get_scaling_factor(), inst->model_instance->get_mirror()));
            volume_hull.translate(inst->shift - inst->print_object->center_offset());

            if (print_config.enable_wrapping_detection.value && !intersection(wrapping_poly, volume_hull).empty()) {
                // return {inst->model_instance->get_object()->name + L(" is too close to clumping detection area, there may be collisions when printing.") + "\n",
                //        inst->model_instance->get_object()};
                //ORCA: Pass ModelInstance instead of ModelObject
                return {(boost::format(L("%1% is too close to the clumping detection area. There may be collisions when printing.")) % inst->model_instance->get_object()->name).str() + "\n",
                        inst->model_instance};
            }
            current_instance_hulls.emplace_back(volume_hull);
        }
        if (const std::optional<BedExclusionCollision> exclusion_collision = colliding_bed_exclusion(
                print, *inst->print_object, *inst->model_instance, exclusion_volumes); exclusion_collision.has_value()) {
            const std::string message = !exclusion_collision->collision_volume ?
                (boost::format(L("%1% is too close to exclusion area. There may be collisions when printing.")) % inst->model_instance->get_object()->name).str() :
                is_auto_filament_map_mode(print.get_filament_map_mode()) && print.filament_map_assigns_tools() ?
                    (boost::format(L("%1% intersects collision volumes for every available extruder.")) % inst->model_instance->get_object()->name).str() :
                    (boost::format(L("%1% intersects a collision volume for extruder %2%.")) % inst->model_instance->get_object()->name % (exclusion_collision->extruder_id + 1)).str();
            return {message + "\n", inst->model_instance};
        }

        if (!intersection(convex_hulls_other, current_instance_hulls).empty()) {
            if (warning) {
                if (warning->string.empty()) {
                    warning->string = (boost::format(L("%1% is too close to others, and collisions may be caused.")) % inst->model_instance->get_object()->name).str();
                    // warning->object = inst->model_instance->get_object();
                    //ORCA: Pass ModelInstance instead of ModelObject for better selection
                    warning->object = inst->model_instance;
                } else {
                    warning->string += "\n" + (boost::format(L("%1% is too close to others, and collisions may be caused.")) % inst->model_instance->get_object()->name).str();
                    // ORCA: Keep the first object so jump works
                    if (!warning->object) warning->object = inst->model_instance;
                }
                warning->is_warning = true;
                warning->type = STRING_EXCEPT_OBJECT_COLLISION_IN_LAYER_PRINT;
            }
        }
        append(convex_hulls_other, current_instance_hulls);
    }

    //BBS: add the wipe tower check logic
    const PrintConfig &       config   = print.config();
    // Custom G-code tool changes (MultiAsSingle) build a real tower on a plate whose objects
    // all use one filament, so they have to be counted or the hull below collapses to a point.
    int                 filaments_count = print.extruders(true).size();
    int                 plate_index = print.get_plate_index();
    const Vec3d         plate_origin = print.get_plate_origin();
    float               x            = config.wipe_tower_x.get_at(plate_index) + plate_origin(0);
    float               y            = config.wipe_tower_y.get_at(plate_index) + plate_origin(1);
    float               a            = config.wipe_tower_rotation_angle.value;
    //float               v            = config.wiping_volume.value;

    // The estimate resolves the effective width (a rib wall squares the tower).
    const WipeTowerData &wipe_tower_estimate = print.wipe_tower_data(filaments_count);
    float                width               = wipe_tower_estimate.width;
    float                depth               = wipe_tower_estimate.depth;
    float                brim_width          = wipe_tower_estimate.brim_width;

    Polygons convex_hulls_temp;
    if (print.has_wipe_tower()) {
        if (!print.is_step_done(psWipeTower)) {
            Polygon wipe_tower_convex_hull;
            wipe_tower_convex_hull.points.emplace_back(scale_(x), scale_(y));
            wipe_tower_convex_hull.points.emplace_back(scale_(x + width), scale_(y));
            wipe_tower_convex_hull.points.emplace_back(scale_(x + width), scale_(y + depth));
            wipe_tower_convex_hull.points.emplace_back(scale_(x), scale_(y + depth));
            wipe_tower_convex_hull.rotate(Geometry::deg2rad(a), Point(scale_(x), scale_(y)));
            convex_hulls_temp.push_back(wipe_tower_convex_hull);
        } else {
            //here, wipe_tower_polygon is not always convex.
            Polygon wipe_tower_polygon;
            if (print.wipe_tower_data().wipe_tower_mesh_data)
                wipe_tower_polygon = print.wipe_tower_data().wipe_tower_mesh_data->bottom;
            wipe_tower_polygon.rotate(Geometry::deg2rad(a));
            wipe_tower_polygon.translate(Point(scale_(x), scale_(y)));
            convex_hulls_temp.push_back(wipe_tower_polygon);
        }
        // The side scrape of the multi-diameter tower takes the nozzle outside the tower wall without
        // depositing anything, so the checks below reserve that ring as well: one scrape length outside the
        // line that sits the wall gap outside the wall.
        if (const double side_scrape_margin = prime_tower_side_scrape_margin(config); side_scrape_margin > 0.)
            convex_hulls_temp = offset(convex_hulls_temp, float(scaled(side_scrape_margin)));
    }
    // Post-generation the mesh bottom already carries the brim. Pre-generation the body grows
    // by the brim only when its width is explicit; the auto brim and a Type2 cone base depend on
    // the tower height, exact only once generated, so they only warn here - the exact footprint
    // is re-checked in _make_wipe_tower.
    const bool exact_footprint     = print.is_step_done(psWipeTower);
    Polygons   tower_polys_checked = (!exact_footprint && config.prime_tower_brim_width.value >= 0) ?
                                         offset(convex_hulls_temp, float(scale_(brim_width))) :
                                         convex_hulls_temp;
    Polygons tower_polys_estimated;
    if (!exact_footprint && !convex_hulls_temp.empty()) {
        double max_height = 0.;
        for (const PrintObject *object : print.objects())
            max_height = std::max(max_height, unscale_(object->size().z()));
        Polygon base = estimate_wipe_tower_first_layer_outline(config, print.wipe_tower_type(), width, depth, max_height);
        base.rotate(Geometry::deg2rad(a));
        base.translate(Point(scale_(x), scale_(y)));
        tower_polys_estimated = offset(base, float(scale_(brim_width)));
    }
    // Object proximity stays a body-only warning: brim near-misses would newly warn on
    // many setups that print fine. The side scrape takes the nozzle outside the tower wall, so the
    // body grows by that margin here.
    const double side_scrape_margin = prime_tower_side_scrape_margin(config);
    const Polygons tower_polys_scraped = side_scrape_margin > 0. ? offset(convex_hulls_temp, float(scale_(side_scrape_margin))) :
                                                                   convex_hulls_temp;
    if (!intersection(convex_hulls_other, tower_polys_scraped).empty()) {
        if (warning) {
            warning->string += L("Prime tower is too close to others, and collisions may be caused.\n");
        }
    }
    if (!intersection(prime_tower_exclude_polys, tower_polys_checked).empty()) {
        return {L("Prime tower is too close to an exclusion area, and collisions will be caused.\n")};
    }
    if (print_config.enable_wrapping_detection.value && !intersection({wrapping_poly}, tower_polys_checked).empty()) {
        return {L("Prime tower is too close to the clumping detection area, and collisions will be caused.\n")};
    }
    if (warning && !intersection(prime_tower_exclude_polys, tower_polys_estimated).empty()) {
        warning->string += L("Prime tower is too close to an exclusion area. There may be collisions when printing.") + "\n";
    }
    if (warning && print_config.enable_wrapping_detection.value && !intersection({wrapping_poly}, tower_polys_estimated).empty()) {
        warning->string += L("Prime tower is too close to the clumping detection area. There may be collisions when printing.") + "\n";
    }
    // No gate on "is there a tower": one that is not printed estimates to zero, so the hulls
    // are degenerate and every check passes. Re-deriving it here missed the wrapping-detection
    // tower on a single-filament plate.
    Polygons    printable_polys = print.get_extruder_shared_printable_polygon();
    const Point plate_shift(scale_(plate_origin.x()), scale_(plate_origin.y()));
    for (Polygon &p : printable_polys)
        p.translate(plate_shift);
    if (!diff(tower_polys_checked, printable_polys).empty()) {
        // Moving the tower does not help when no area is reached by every extruder.
        if (printable_polys.empty())
            return {L("The extruder printable areas share no common area, so the prime tower cannot be printed.\n")};
        return {L("Prime tower is partially outside the printable area, and it cannot be printed.\n")};
    }
    if (warning && !diff(tower_polys_estimated, printable_polys).empty())
        warning->string += L("Prime tower is partially outside the printable area, and it cannot be printed.\n");
    return {};
}

FilamentCompatibilityType Print::check_multi_filaments_compatibility(
    const std::vector<std::string>& filament_types,
    const std::vector<int>& nozzle_temperatures,
    const std::vector<int>& nozzle_temperature_range_lows,
    const std::vector<int>& nozzle_temperature_range_highs)
{
    const size_t filament_count = filament_types.size();
    if (filament_count < 2)
        return FilamentCompatibilityType::Compatible;

    std::vector<int> resolved_temperatures(filament_count, 0);
    std::vector<int> resolved_range_lows(filament_count, 0);
    std::vector<int> resolved_range_highs(filament_count, 0);
    for (size_t i = 0; i < filament_count; ++i) {
        int range_low = (i < nozzle_temperature_range_lows.size()) ? nozzle_temperature_range_lows[i] : 0;
        int range_high = (i < nozzle_temperature_range_highs.size()) ? nozzle_temperature_range_highs[i] : 0;

        if (range_low == 0 || range_high == 0) {
            int default_low = range_low;
            int default_high = range_high;
            MaterialType::get_temperature_range(filament_types[i], default_low, default_high);
            if (range_low == 0)
                range_low = default_low;
            if (range_high == 0)
                range_high = default_high;
        }

        if (range_low >= range_high)
            return FilamentCompatibilityType::InvalidTemperatureRange;

        int print_temperature = (i < nozzle_temperatures.size()) ? nozzle_temperatures[i] : 0;

        resolved_temperatures[i] = print_temperature;
        resolved_range_lows[i] = range_low;
        resolved_range_highs[i] = range_high;
    }

    for (size_t i = 0; i < filament_count; ++i) {
        for (size_t j = i + 1; j < filament_count; ++j) {
            const bool i_temp_is_compatible_with_j =
                resolved_temperatures[i] >= resolved_range_lows[j] &&
                resolved_temperatures[i] <= resolved_range_highs[j];
            const bool j_temp_is_compatible_with_i =
                resolved_temperatures[j] >= resolved_range_lows[i] &&
                resolved_temperatures[j] <= resolved_range_highs[i];

            if (i_temp_is_compatible_with_j && j_temp_is_compatible_with_i)
                continue;

            // Range-only rule: any pair outside mutual recommended ranges is incompatible.
            return FilamentCompatibilityType::HighLowMixed;
        }
    }

    return FilamentCompatibilityType::Compatible;
}

bool Print::is_filaments_compatible(const std::vector<int>& filament_types)
{
    bool has_high_temperature_filament = false;
    bool has_low_temperature_filament = false;

    for (const auto& type : filament_types) {
        if (type == FilamentTempType::HighTemp)
            has_high_temperature_filament = true;
        else if (type == FilamentTempType::LowTemp)
            has_low_temperature_filament = true;
    }

    if (has_high_temperature_filament && has_low_temperature_filament)
        return false;

    return true;
}
int Print::get_compatible_filament_type(const std::set<int>& filament_types)
{
    bool has_high_temperature_filament = false;
    bool has_low_temperature_filament = false;

    for (const auto& type : filament_types) {
        if (type == FilamentTempType::HighTemp)
            has_high_temperature_filament = true;
        else if (type == FilamentTempType::LowTemp)
            has_low_temperature_filament = true;
    }

    if (has_high_temperature_filament && has_low_temperature_filament)
        return HighLowCompatible;
    else if (has_high_temperature_filament)
        return HighTemp;
    else if (has_low_temperature_filament)
        return LowTemp;
    return HighLowCompatible;
}

std::vector<unsigned int> Print::layer_height_filaments() const
{
    auto filaments = expand_mixed_filaments(this->extruders(), m_config.filament_is_mixed.values,
                                           m_config.filament_mixed_components.values);
    sort_remove_duplicates(filaments);
    return filaments;
}

//BBS: this function is used to check whether multi filament can be printed
StringObjectException Print::check_multi_filament_valid(const Print& print)
{
    auto print_config = print.config();
    const std::string incompatible_temp_msg = L("Selected nozzle temperatures are incompatible. Each filament's nozzle temperature must fall within the recommended nozzle temperature range of the other filaments. Otherwise, nozzle clogging or printer damage may occur.");
    const std::string invalid_temp_range_msg = L("Invalid recommended nozzle temperature range. The lower bound must be lower than the upper bound.");
    const std::string incompatible_temp_msg_preferences_enable = L("If you still want to print, you can enable the option in Preferences / Behaviour / Prepare / Remove mixed temperature restriction.");
    if(print_config.print_sequence == PrintSequence::ByObject) {// use ByObject valid under ByObject print sequence
        bool has_incompatible_object = false;
        bool enable_mix_printing = !print.need_check_multi_filaments_compatibility();
        StringObjectException ret;

        for (const auto &objectID_t : print.print_object_ids()) {
            std::set<int> obj_used_extruder_ids;
            auto                     print_object = print.get_object(objectID_t);// current object
            if (print_object){
                auto object_extruders_t = print_object->object_extruders(); // object used extruder
                for (unsigned int extruder : object_extruders_t) {
                    obj_used_extruder_ids.insert(static_cast<int>(extruder));
                }
            }

            if (print_object->has_support_material()) { // extruder used by supports
                auto num_extruders                 = (unsigned int) print_config.filament_diameter.size();
                assert(print_object->config().support_filament >= 0);
                if (print_object->config().support_filament >= 1 && (unsigned int)print_object->config().support_filament < num_extruders + 1)
                    obj_used_extruder_ids.insert((unsigned int) print_object->config().support_filament - 1);//0-based extruder id
                assert(print_object->config().support_interface_filament >= 0);
                if (print_object->config().support_interface_filament >= 1 && (unsigned int)print_object->config().support_interface_filament < num_extruders + 1)
                    obj_used_extruder_ids.insert((unsigned int) print_object->config().support_interface_filament - 1);
            }
            if (print_object->has_brim() && print_object->config().brim_filament_id.value > 0)
                obj_used_extruder_ids.insert(print_object->config().brim_filament_id.value - 1);
            std::vector<std::string> filament_types;
            std::vector<int> nozzle_temperatures;
            std::vector<int> nozzle_temperature_range_lows;
            std::vector<int> nozzle_temperature_range_highs;
            filament_types.reserve(obj_used_extruder_ids.size());
            nozzle_temperatures.reserve(obj_used_extruder_ids.size());
            nozzle_temperature_range_lows.reserve(obj_used_extruder_ids.size());
            nozzle_temperature_range_highs.reserve(obj_used_extruder_ids.size());

            for (const auto &extruder_idx : obj_used_extruder_ids) {
                filament_types.push_back(print_config.filament_type.get_at(extruder_idx));
                nozzle_temperatures.push_back(print_config.nozzle_temperature.get_at(extruder_idx));
                nozzle_temperature_range_lows.push_back(print_config.nozzle_temperature_range_low.get_at(extruder_idx));
                nozzle_temperature_range_highs.push_back(print_config.nozzle_temperature_range_high.get_at(extruder_idx));
            }

            auto compatibility = check_multi_filaments_compatibility(
                filament_types,
                nozzle_temperatures,
                nozzle_temperature_range_lows,
                nozzle_temperature_range_highs); // check for each object
            if (compatibility == FilamentCompatibilityType::InvalidTemperatureRange) {
                ret.string = invalid_temp_range_msg;
                return ret;
            }
            if (compatibility != FilamentCompatibilityType::Compatible) {
                has_incompatible_object = true;
                break;
            }
        }
        if (has_incompatible_object){
            if (enable_mix_printing) {
                ret.string     = incompatible_temp_msg;
                ret.is_warning = true;
            } else
                ret.string = incompatible_temp_msg + " " + incompatible_temp_msg_preferences_enable;
        }
        return ret;
    }
    std::vector<unsigned int> extruders = print.extruders();
    std::vector<std::string> filament_types;
    std::vector<int> nozzle_temperatures;
    std::vector<int> nozzle_temperature_range_lows;
    std::vector<int> nozzle_temperature_range_highs;
    filament_types.reserve(extruders.size());
    nozzle_temperatures.reserve(extruders.size());
    nozzle_temperature_range_lows.reserve(extruders.size());
    nozzle_temperature_range_highs.reserve(extruders.size());
    for (const auto& extruder_idx : extruders) {
        filament_types.push_back(print_config.filament_type.get_at(extruder_idx));
        nozzle_temperatures.push_back(print_config.nozzle_temperature.get_at(extruder_idx));
        nozzle_temperature_range_lows.push_back(print_config.nozzle_temperature_range_low.get_at(extruder_idx));
        nozzle_temperature_range_highs.push_back(print_config.nozzle_temperature_range_high.get_at(extruder_idx));
    }

    auto compatibility = check_multi_filaments_compatibility(
        filament_types,
        nozzle_temperatures,
        nozzle_temperature_range_lows,
        nozzle_temperature_range_highs);
    bool enable_mix_printing = !print.need_check_multi_filaments_compatibility();

    StringObjectException ret;

    if (compatibility == FilamentCompatibilityType::InvalidTemperatureRange) {
        ret.string = invalid_temp_range_msg;
        return ret;
    }

    if(compatibility != FilamentCompatibilityType::Compatible){
        if(enable_mix_printing){
            ret.string = incompatible_temp_msg;
            ret.is_warning = true;
        }
        else{
            ret.string = incompatible_temp_msg + " " + incompatible_temp_msg_preferences_enable;
        }
    }

    return ret;
}

// Height-range spiral vase: the regions of one spiral band are printed as a single continuous wall,
// so they must be perimeter compatible. Global spiral vase mode is validated in Print::validate().
static StringObjectException validate_range_spiral_vase_regions(const Print &print)
{
    for (const PrintObject *object : print.objects()) {
        const PrintObjectRegions *shared_regions = object->shared_regions();
        if (shared_regions == nullptr)
            continue;
        for (const PrintObjectRegions::LayerRangeRegions &layer_range : shared_regions->layer_ranges) {
            if (!dynamic_config_range_spiral_mode(layer_range.config))
                continue;
            const PrintRegion *reference = nullptr;
            for (const PrintObjectRegions::VolumeRegion &volume_region : layer_range.volume_regions) {
                const PrintRegion *region = volume_region.region;
                if (region == nullptr)
                    continue;
                if (reference == nullptr)
                    reference = region;
                else if (!Layer::is_perimeter_compatible(print, *reference, *region))
                    return { L("Spiral (vase) mode does not work when an object contains more than one material."), nullptr, "range_spiral_mode" };
            }
        }
    }
    return {};
}

// Precondition: Print::validate() requires the Print::apply() to be called its invocation.
//BBS: refine seq-print validation logic
// The exception's own message is just "Errors"; the detail is in the per-object errors,
// whose object id is the PrintObject's.
std::string Print::slicing_errors_message(const SlicingErrors &errors) const
{
    std::string message;
    for (const SlicingError &error : errors.errors_) {
        std::string object_name;
        for (const PrintObject *object : m_objects)
            if (object->id().id == error.objectId()) {
                object_name = object->model_object()->name;
                break;
            }
        if (!message.empty())
            message += "\n";
        message += object_name.empty() ? std::string(error.what()) : object_name + ": " + error.what();
    }
    return message;
}

// Orca: the layering a prime tower needs, all objects sharing their layers over the height they have in common.
StringObjectException Print::validate_wipe_tower_layering() const
{
    if (m_objects.size() < 2)
        return {};
    const bool has_custom_layering = std::any_of(m_objects.begin(), m_objects.end(),
        [](const PrintObject *object) { return object->model_object()->has_custom_layering(); });
    std::vector<std::vector<coordf_t>> layer_height_profiles(m_objects.size());
    auto layer_height_profile = [this, &layer_height_profiles](const size_t print_object_idx) -> const std::vector<coordf_t>& {
        std::vector<coordf_t> &profile = layer_height_profiles[print_object_idx];
        if (profile.empty())
            PrintObject::update_layer_height_profile(*m_objects[print_object_idx]->model_object(), m_objects[print_object_idx]->slicing_parameters(), profile);
        return profile;
    };

    const SlicingParameters &slicing_params0 = m_objects.front()->slicing_parameters();
    size_t                  tallest_object_idx = 0;
    for (size_t i = 1; i < m_objects.size(); ++ i) {
        const PrintObject       *object         = m_objects[i];
        const SlicingParameters &slicing_params = object->slicing_parameters();
        if (std::abs(slicing_params.first_print_layer_height - slicing_params0.first_print_layer_height) > EPSILON ||
            std::abs(slicing_params.layer_height             - slicing_params0.layer_height            ) > EPSILON)
            return {L("A prime tower requires that all objects have the same layer height."), object, "initial_layer_print_height"};
        if (slicing_params.raft_layers() != slicing_params0.raft_layers())
            return {L("A prime tower requires that all objects are printed over the same number of raft layers."), object, "raft_layers"};
        // BBS: support gap can be multiple of object layer height, remove _L()
#if 0
        if (slicing_params0.gap_object_support != slicing_params.gap_object_support ||
            slicing_params0.gap_support_object != slicing_params.gap_support_object)
            return {L("The prime tower is only supported for multiple objects if they are printed with the same support_top_z_distance."), object};
#endif
        if (!equal_layering(slicing_params, slicing_params0))
            return  { L("A prime tower requires that all objects are sliced with the same layer height."), object };
        if (has_custom_layering) {
            auto &lh         = layer_height_profile(i);
            auto &lh_tallest = layer_height_profile(tallest_object_idx);
            if (*(lh.end() - 2) > *(lh_tallest.end() - 2))
                tallest_object_idx = i;
        }
    }

    // Multi-diameter mode, as Bambu Studio 2.9.2 (Print::validate, allow_commensurate_custom_layering): the prime
    // tower merges the layers of the objects only when every layer height is a whole multiple of the smallest one.
    // Every object is sliced on the fine grid of the plate then, so their layers need not be the same, and the
    // check of identical layers below is skipped as Bambu Studio does.
    const bool commensurate_layering = has_custom_layering && multi_nozzle_diameter_mode_enabled(m_full_print_config);
    if (commensurate_layering) {
        double base_layer_height = std::numeric_limits<double>::max();
        for (size_t idx_object = 0; idx_object < m_objects.size(); ++idx_object) {
            const std::vector<coordf_t> &profile = layer_height_profile(idx_object);
            for (size_t idx_height = 1; idx_height < profile.size(); idx_height += 2)
                if (profile[idx_height] > EPSILON)
                    base_layer_height = std::min(base_layer_height, double(profile[idx_height]));
        }
        for (size_t idx_object = 0; idx_object < m_objects.size(); ++idx_object) {
            const std::vector<coordf_t> &profile = layer_height_profile(idx_object);
            for (size_t idx_height = 1; idx_height < profile.size(); idx_height += 2)
                if (std::abs(profile[idx_height] - std::round(profile[idx_height] / base_layer_height) * base_layer_height) > EPSILON)
                    return {L("The prime tower is only supported if all objects have the same variable layer height.")};
        }
    }

    // BBS: remove obsolete logics and _L()
    if (has_custom_layering && ! commensurate_layering) {
        std::vector<std::vector<coordf_t>> layer_z_series;
        layer_z_series.assign(m_objects.size(), std::vector<coordf_t>());

        for (size_t idx_object = 0; idx_object < m_objects.size(); ++idx_object) {
            layer_z_series[idx_object] = generate_object_layers(m_objects[idx_object]->slicing_parameters(), layer_height_profile(idx_object), m_objects[idx_object]->precise_z_height());
        }

        for (size_t idx_object = 0; idx_object < m_objects.size(); ++idx_object) {
            if (idx_object == tallest_object_idx) continue;
            // Orca: check that the objects are sliced at the same Z over the height they share. The
            // profiles themselves cannot be compared: one that ends at a lower object's top has an
            // entry there that the tallest object's profile lacks, though both give the same layers.
            const std::vector<coordf_t> &layers         = layer_z_series[idx_object];
            const std::vector<coordf_t> &layers_tallest = layer_z_series[tallest_object_idx];
            const coordf_t eps = 0.5 * EPSILON; // layers closer than EPSILON will be merged later. Let's make
            // this check a bit more sensitive to make sure we never consider two different layers as one.
            for (size_t i = 0; i < layers.size() && i < layers_tallest.size(); ++i)
                if (std::abs(layers[i] - layers_tallest[i]) > eps)
                    return {L("The prime tower is only supported if all objects have the same variable layer height.")};
        }
    }
    return {};
}

// Orca: a tower is printed only on a tool change. When the parts themselves use one filament, the only
// tool changes can come from support printed with another filament, and only slicing tells whether
// there is any support at all.
bool Print::wipe_tower_certain_before_slicing() const
{
    if (! this->has_wipe_tower())
        return false;
    if ((m_config.enable_wrapping_detection.value && m_config.wrapping_exclude_area.values.size() > 2) || this->enable_timelapse_print())
        return true;
    std::vector<unsigned int> extruders = this->object_extruders();
    this->append_tool_change_extruders(extruders);
    sort_remove_duplicates(extruders);
    return extruders.size() > 1;
}

// Painted all over, the object prints only its painted filaments, unless the segmented region
// max width or interlocking depth limits the paint to a band and fills the rest with its own filament.
// Beam interlocking turns that band off.
bool Print::append_painted_everywhere_extruders(const PrintObjectConfig &config, const ModelObject &mo, std::vector<unsigned int> &extruders)
{
    if (! ((config.interlocking_beam.value ||
            (config.mmu_segmented_region_max_width.value == 0. && config.mmu_segmented_region_interlocking_depth.value == 0.)) &&
           std::all_of(mo.volumes.begin(), mo.volumes.end(), [](const ModelVolume *volume) {
               return !volume->is_model_part() || volume->is_mm_painted_everywhere();
           })))
        return false;
    for (const ModelVolume *volume : mo.volumes)
        if (volume->is_model_part())
            for (size_t filament_id : volume->get_extruders_from_multi_material_painting())
                extruders.push_back(static_cast<unsigned int>(filament_id));
    return true;
}

StringObjectException Print::validate(std::vector<StringObjectException> *warnings, Polygons* collison_polygons, std::vector<std::pair<Polygon, float>>* height_polygons) const
{
    auto add_warning = [warnings](StringObjectException w) {
        w.is_warning = true;
        if (warnings != nullptr)
            warnings->push_back(std::move(w));
    };
    auto warn = [&](std::string msg, std::string opt_key = "", const ObjectBase* object = nullptr) {
        StringObjectException w;
        w.string  = std::move(msg);
        w.opt_key = std::move(opt_key);
        w.object  = object;
        add_warning(std::move(w));
    };

    std::vector<unsigned int> extruders = this->extruders();
    unsigned int nozzles = m_config.nozzle_diameter.size();

    if (m_objects.empty())
        return {std::string()};

    if (extruders.empty())
        return { L("No extrusions under current settings.") };

    // A lane_feeds list that does not parse gives the topology no unit, so it is an error.
    const std::string &lane_feeds_text = m_config.lane_feeds.value;
    if (reads_lane_feeds(m_config, m_reported_capabilities ? &*m_reported_capabilities : nullptr) &&
        lane_feeds_text.find_first_not_of(" \t\r\n") != std::string::npos) {
        if (parse_lane_feed_list(lane_feeds_text, this->topology()->tool_positions()).empty()) {
            StringObjectException err;
            // TRN %1% is the number of toolheads and %2% is the largest number of entries. 1:2 is an example of a toolhead
            // and a position on it, not a placeholder.
            err.string  = Slic3r::format(L("\"Toolhead each lane feeds\" must be a comma-separated list with one entry per lane. "
                                           "Each entry is a toolhead number from 1 to %1%. An entry for a toolhead that holds several nozzles can add a colon "
                                           "and a position on that toolhead, such as 1:2. The number of entries cannot be more than %2%."),
                                         nozzles, MAXIMUM_EXTRUDER_NUMBER);
            err.opt_key = "lane_feeds";
            return err;
        }
    }

    const auto layer_filaments = layer_height_filaments();
    for (unsigned int filament : layer_filaments)
        if (const double height = extruder_layer_height_for_filament(m_config, filament + 1, 0.); !std::isfinite(height) || height < 0.)
            return {L("Extruder layer heights must be finite, non-negative values."), nullptr, "extruder_layer_height"};
    // Automatic grouping has not chosen physical tools yet, so their height overrides cannot be resolved.
    if ((m_range_layer_height_grid > 0. || has_extruder_layer_heights(m_config)) &&
        filament_map_assigns_tools() && is_auto_filament_map_mode(m_config.filament_map_mode.value))
        return {L("Assign filaments to extruders manually before using per-extruder layer heights."), nullptr, "filament_map_mode"};
    if (std::any_of(m_objects.begin(), m_objects.end(), [](const PrintObject *object) { return has_extruder_layer_heights(*object); })) {
        if (m_config.spiral_mode)
            return {L("Per-extruder layer heights cannot be used with spiral vase mode."), nullptr, "extruder_layer_height"};
        for (const PrintObject *object : m_objects) {
            if (!has_extruder_layer_heights(*object))
                continue;
            for (const PrintRegion &region : object->all_regions()) {
                const PrintRegionConfig &config = region.config();
                const auto height = [&](unsigned int filament) {
                    return region_layer_height_for_filament(m_config, config, filament, object->config().layer_height.value);
                };
                std::vector<unsigned int> used;
                region.collect_object_printing_extruders(*this, used);
                for (unsigned int filament : used)
                    if (!extruder_layer_height_range(m_config, filament + 1).contains(height(filament + 1)))
                        return {L("An extruder layer height is outside that extruder's layer height limits."), object, "extruder_layer_height"};
                if (config.wall_loops.value > 1 &&
                    std::abs(height(config.outer_wall_filament_id.value) - height(config.inner_wall_filament_id.value)) > EPSILON)
                    return {L("Inner and outer walls of one part must use matching extruder layer heights."), object, "inner_wall_filament_id"};
                if ((config.top_shell_layers.value > 0 && std::abs(height(config.top_surface_filament_id.value) - height(config.internal_solid_filament_id.value)) > EPSILON) ||
                    (config.bottom_shell_layers.value > 0 && std::abs(height(config.bottom_surface_filament_id.value) - height(config.internal_solid_filament_id.value)) > EPSILON))
                    return {L("Solid infill and top and bottom surfaces of one part must use matching extruder layer heights."), object, "internal_solid_filament_id"};
            }
            if (object->slicing_parameters().layer_height < 0.01 - EPSILON)
                return {L("Extruder layer heights must share a slicing step of at least 0.01 mm."), object, "extruder_layer_height"};
            if (!object->model_object()->layer_height_profile.get().empty())
                return {L("Clear variable layer heights before using per-extruder layer heights."), object, "extruder_layer_height"};
            for (unsigned int filament : object->printing_extruders()) {
                const double height = extruder_layer_height_for_filament(m_config, filament + 1, object->config().layer_height.value);
                if (!extruder_layer_height_range(m_config, filament + 1).contains(height))
                    return {L("An extruder layer height is outside that extruder's layer height limits."), object, "extruder_layer_height"};
            }
        }
    }

    // extruders includes the wipe tower. Add plate tool changes that match ToolOrdering's mode,
    // sequence and index conditions, then expand mixed slots. Layers do not exist yet here, so
    // a change stored above the final printed layer can still be included.
    auto used_filaments = [this, &extruders]() {
        std::vector<unsigned int> used = extruders;
        const unsigned int         num_filaments = unsigned(m_config.filament_diameter.size());
        const CustomGCode::Info    custom_gcodes = CustomGCode::effective_custom_gcodes(m_model.get_curr_plate_custom_gcodes(), m_full_print_config);
        if (num_filaments > 1 && this->object_extruders().size() == 1 &&
            m_config.print_sequence != PrintSequence::ByObject &&
            custom_gcodes.mode == CustomGCode::MultiAsSingle) {
            for (const CustomGCode::Item &item : custom_gcodes.gcodes) {
                if (item.type != CustomGCode::ToolChange)
                    continue;
                // ToolOrdering uses 1-based item.extruder and clamps values above the filament
                // count to T0; skip invalid or clamped values rather than underflowing.
                if (item.extruder < 1 || size_t(item.extruder) > num_filaments)
                    continue;
                used.push_back(unsigned(item.extruder - 1));
            }
        }
        return expand_mixed_filaments(used, m_config.filament_is_mixed.values, m_config.filament_mixed_components.values);
    };

    // Toolhead (1-based) of each filament, when the printer lists the toolhead each lane feeds.
    const std::vector<int> filament_toolheads = configured_lane_feeds(m_config);
    const size_t           tool_count         = nozzles;
    if (!filament_toolheads.empty()) {
        std::vector<int> used_filaments_per_toolhead(tool_count, 0);
        for (unsigned int slot : used_filaments()) {
            if (slot >= filament_toolheads.size()) {
                StringObjectException err;
                // TRN %1% is the filament number as shown in the filament list, starting from 1.
                err.string  = Slic3r::format(L("Filament %1% has no toolhead in \"Toolhead each lane feeds\"."), slot + 1);
                err.opt_key = "lane_feeds";
                return err;
            }
            ++used_filaments_per_toolhead[filament_toolheads[slot] - 1];
        }
        if (this->has_wipe_tower() &&
            std::any_of(used_filaments_per_toolhead.begin(), used_filaments_per_toolhead.end(), [](int count) { return count > 1; }))
            warn(L("The prime tower does not use the flushing volumes when a toolhead changes filament. "
                   "It only primes, so the filament change itself has to purge the previous filament."),
                 "lane_feeds");
    } else if (!this->filament_map_assigns_tools() && !m_config.single_extruder_multi_material.value) {
        // Orca: on a printer that addresses a filament slot as a physical tool, a used slot past the
        // configured tool count can emit a tool the machine does not have. Warn without blocking.
        // Printers whose filament_map assigns the extruders, and single-extruder multi-material printers,
        // map several filaments onto a nozzle.
        std::vector<unsigned int> missing;
        for (unsigned int slot : used_filaments())
            if (slot >= tool_count)
                missing.push_back(slot + 1);
        std::sort(missing.begin(), missing.end());
        missing.erase(std::unique(missing.begin(), missing.end()), missing.end());
        if (!missing.empty()) {
            std::string slot_list;
            for (size_t i = 0; i < missing.size(); ++i) {
                if (i > 0)
                    slot_list += ", ";
                slot_list += std::to_string(missing[i]);
            }
            // TRN %1% is a comma-separated list of 1-based filament slots, %2% the configured tool count.
            warn(Slic3r::format(L("The print uses filament slots past the configured tool count (used: %1%; configured: %2%). The generated G-code may use a tool the printer does not have."),
                               slot_list, tool_count));
        }
    }

    // Mixed nozzle sizes: every size a filament asks for needs a hotend of that size in the rack.
    if (multi_nozzle_diameter_mode_enabled(m_full_print_config)) {
        const std::vector<double> missing = MultiNozzleUtils::missing_rack_nozzle_diameters(*this->topology(), m_config, extruders);
        if (!missing.empty()) {
            std::string sizes;
            for (double d : missing)
                sizes += (sizes.empty() ? "" : ", ") + float_to_string_decimal_point(d) + " mm";
            StringObjectException err;
            // TRN %1% is a list of nozzle sizes such as "0.6 mm, 0.8 mm".
            err.string  = Slic3r::format(L("No hotend of this size is installed in the rack: %1%. Install one and sync the printer, or "
                                           "choose another nozzle size for the filament."), sizes);
            err.opt_key = "filament_diameter_map";
            return err;
        }
    }

    // A flow ratio of 0 would extrude nothing, and a nil one would write NaN extrusion lengths.
    {
        const std::vector<double> &flow_ratios = m_config.filament_flow_ratio.values;
        const std::vector<int>    &self_index  = m_config.filament_self_index.values;
        for (size_t column = 0; column < flow_ratios.size(); ++column) {
            // filament_self_index maps a column to its filament once the filament arrays hold one column per variant
            const unsigned int filament_id = self_index.size() == flow_ratios.size() ? self_index[column] - 1 : column;
            if (flow_ratios[column] > 0. || !std::binary_search(extruders.begin(), extruders.end(), filament_id))
                continue;
            StringObjectException err;
            // TRN %1% is the filament number as shown in the filament list, starting from 1.
            err.string  = Slic3r::format(L("The flow ratio of filament %1% must be greater than 0."), filament_id + 1);
            err.opt_key = "filament_flow_ratio";
            return err;
        }
    }

    // IDEX/IQEX: block multi-color in non-primary parallel modes when the active
    // configuration can't physically support it (no within-gantry toolchange path
    // or MMU lane sharing). See imex_multicolor_block_reason() for the full rule.
    // Both IMEX checks below need the active mode's tools string and its declared primary,
    // so imex_resolve_routing() derives them once for the whole block -- and is the same call
    // the plater's pre-slice warning makes, so the two cannot describe the plate differently.
    // Note this block is NOT gated on extruders.size() > 1: the primary
    // routing check applies to a single-filament plate too, which is its most common case.
    if (m_config.is_imex.value && !m_objects.empty()) {
        const std::string& parallel_mode = m_objects.front()->config().imex_parallel_mode.value;
        if (!parallel_mode.empty() && parallel_mode != kImexPrimaryMode) {
            // Tool changes added from the layer slider switch heads mid-print as a painted color
            // does, so they count here, as the plate's warning badge counts them.
            const std::vector<unsigned int> imex_extruders = this->extruders(/*conside_custom_gcode=*/true);
            std::vector<int> used_filaments_0b;
            std::vector<int> used_slots_1b;
            used_filaments_0b.reserve(imex_extruders.size());
            used_slots_1b.reserve(imex_extruders.size());
            for (unsigned int e : imex_extruders) {
                used_filaments_0b.push_back((int)e);
                used_slots_1b.push_back((int)e + 1);
            }

            // The active mode's tools string, its declared primary, and whether this plate's
            // filaments reach that primary are all derived ONCE, here. The plater's pre-slice
            // warning (collect_imex_warnings) makes the identical call, so the sentence it
            // shows before slicing and the refusal below cannot describe the plate
            // differently. An unresolved mode, and a mode the tools array is too short to
            // cover, both yield an empty roster and no primary.
            const ImexRouting routing = imex_resolve_routing(m_config, parallel_mode, used_slots_1b,
                                                             m_config.physical_extruder_map);

            // A mixed filament is blended at the nozzle by its component toolheads, and a
            // parallel mode is already using those toolheads to print copies or mirrors, so
            // the two cannot run at once -- regardless of where the components are routed.
            //
            // Runs before BOTH rules below. Against the routing rule it would otherwise be
            // reported as merely unrouted: mixed slots are kept at the tail of the filament
            // arrays, past the physical filament count, so on a printer whose logical extruder
            // count equals that count they fall outside physical_extruder_map and resolve to no
            // head. Against the multi-color rule, a mixed slot plus any second filament trips
            // the >1 gate and earns a lecture about gantry topology the user never configured.
            // Being unsupported outright, this dominates both.
            {
                const auto& is_mixed = m_config.filament_is_mixed.values;
                if (std::any_of(used_filaments_0b.begin(), used_filaments_0b.end(),
                                [&](int slot) { return slot >= 0 && slot < (int) is_mixed.size() && is_mixed[slot]; })) {
                    StringObjectException err;
                    // "Mixed filament" is the term the rest of the UI uses -- the button that
                    // creates one, and the sibling refusal for the wipe tower filament.
                    err.string = L("Mixed filaments are not supported in IDEX/IQEX parallel modes. "
                                   "Switch this plate to Primary mode.");
                    err.object = m_objects.front();
                    return err;
                }
            }

            // Multi-color has the more specific rule and its remedies are self-contained
            // (an MMU manifold sharing one head cannot be fixed by switching mode), so it runs
            // ahead of the routing block below, which would otherwise mask it with advice that
            // leads to this error on the next slice. validate() returns on the first error.
            if (used_filaments_0b.size() > 1) {
                const std::string reason = imex_multicolor_block_reason(
                    parallel_mode,
                    routing.active_tools,
                    m_config.imex_tools_per_gantry.value,
                    used_filaments_0b,
                    m_config.physical_extruder_map);
                if (!reason.empty())
                    return { reason };
            }

            // The IMEX Primary tool prints the sliced paths directly, so it can only use a
            // filament the printer's physical_extruder_map routes to it. The ghost filament
            // picker already enforces this for the secondary tools; the primary's filament
            // comes from the ordinary object filament selector, which has no IMEX awareness,
            // so nothing detected the mismatch. collect_imex_warnings() reads the SAME
            // routing.primary_logical off the same derivation, and discards it into a display
            // fallback so its warning still has a filament to name.
            //
            // Blocks rather than warns, matching the multi-color rule above -- but on intent,
            // not on physics, and the distinction matters to anyone tempted to relax it. The
            // emitter does not use the declared primary: it re-derives an effective one from
            // the filament actually in use (GCode.cpp's initial_extruder_id -> pem lookups), so
            // a plate whose only filament sits on a Span tool sharing the primary's gantry does
            // produce coherent G-code. It is refused anyway. A parallel mode exists to run
            // carriages in parallel; a single-colour plate riding one span lane is not that, and
            // silently accepting it would make the mode's declared roster meaningless.
            //
            // Where the routed head is absent from the mode's active tools the plate is broken
            // outright, not merely off-intent: the 1st->2nd layer temperature
            // branch (GCode.cpp, mutually exclusive with the standard path) skips it too, so
            // that head holds nozzle_temperature_initial_layer for the whole job. First-layer
            // temperatures are unaffected -- _print_first_layer_extruder_temperatures is not
            // IMEX-branched -- so this is a stuck-hot nozzle, not a cold one.
            //
            // `primary_unrouted` is the whole condition: a declared primary, a populated
            // routing map, and nothing used reaching it. Blended slots would also read as
            // unrouted -- they sit past the map by construction -- but they never get here,
            // the mixed-filament rule above returns first.
            if (routing.primary_unrouted) {
                std::string routed_list;
                for (int head : routing.routed_heads)
                    routed_list += (routed_list.empty() ? "T" : ", T") + std::to_string(head + 1);
                // Print::apply() normalises physical_extruder_map through
                // effective_physical_extruder_map (PrintApply.cpp) before validate() runs, so
                // an unauthored map arrives here as the identity and every slot is in range.
                // What is left is a printer with more filaments than logical extruders, where
                // the tail slots fall outside the map. Narrow, but without this the sentence
                // ends in a dangling "on .".
                StringObjectException err;
                if (routed_list.empty())
                    err.string = Slic3r::format(
                        // TRN %1% is the IDEX/IQEX mode name, %2% the tool number.
                        L("IDEX/IQEX mode \"%1%\" prints with T%2%, but none of this plate's filaments are on a configured tool. "
                          "Assign a filament loaded on T%2%, or switch this plate to Primary mode."),
                        parallel_mode, routing.primary_phys + 1);
                else
                    err.string = Slic3r::format(
                        // TRN %1% is the IDEX/IQEX mode name, %2% the tool number, %3% a list of tools such as "T1, T2".
                        L("IDEX/IQEX mode \"%1%\" prints with T%2%, but this plate's filaments are on %3%. "
                          "Assign a filament loaded on T%2%, or switch this plate to Primary mode."),
                        parallel_mode, routing.primary_phys + 1, routed_list);
                // Gives the notification a "Jump to <object>" link, which selects the object
                // and switches to Prepare -- directly enabling the first suggested remedy.
                err.object = m_objects.front();
                return err;
            }
        }
    }

    // Belt printer validation: incompatible features.
    if (m_config.belt_printer.value) {
        for (const PrintObject *object : m_objects) {
            if (object->config().raft_layers > 0)
                return { L("Raft is not compatible with belt printer mode.") };
        }
        if (m_config.draft_shield != dsDisabled)
            return { L("Draft shield is not compatible with belt printer mode.") };

        // Belt brim spans many layers and owns the layers below the object, which
        // spiral vase cannot share. The prime tower setting is no obstacle: belt
        // printers never print the classic tower, and the belt purge prism is an
        // ordinary object that never takes a brim.
        if (this->has_belt_brim()) {
            if (m_config.spiral_mode.value)
                return { L("Brim is not compatible with spiral vase mode on a belt printer. "
                           "Disable one of them.") };
        }

        for (const PrintObject *object : m_objects) {
            const PrintObjectConfig &ocfg = object->config();
            // Mirror PrintObject::has_belt_brim(): an inner-only brim needs a positive
            // brim_width (leading/extra widen only the outer ring), so keep this
            // predicate in step or the belt-brim warnings below would fire for a brim
            // that has_belt_brim() rejects.
            const bool wants_brim = ocfg.brim_type != btNoBrim
                                 && (ocfg.brim_type == btInnerOnly
                                         ? ocfg.brim_width.value > 0.
                                         : (ocfg.brim_width.value > 0. || ocfg.leading_brim_length.value > 0.
                                            || ocfg.extra_brim_width.value > 0.));
            if (! wants_brim)
                continue;

            if (! this->has_tilted_belt()) {
                if (std::abs(m_config.belt_slice_rotation_angle.value) > BELT_BRIM_MAX_TILT_DEG)
                    warn(L("The belt is too steep for a brim, so no brim will be generated."),
                         "brim_width", object->model_object());
                else
                    warn(L("A brim is only generated when the belt is tilted. Set a belt tilt angle, "
                           "or remove the brim setting."),
                         "brim_type", object->model_object());
            }

            if (ocfg.brim_type == btAutoBrim || ocfg.brim_type == btEar || ocfg.brim_type == btPainted)
                warn(L("Belt printers support outer and inner brim only. Auto, Mouse ear and Painted "
                       "brim are printed as Outer brim only, using Brim width."),
                     "brim_type", object->model_object());

            if (ocfg.leading_brim_length.value > 0. && ocfg.brim_object_gap.value > 0.)
                warn(L("Brim-object gap separates the leading brim from the object's leading edge, "
                       "which is the edge it is meant to anchor. Set the gap to 0 when using leading "
                       "brim length."),
                     "brim_object_gap", object->model_object());
        }
        if (this->has_belt_brim() && m_objects.size() > 1)
            warn(L("Leading brim length extends ahead of each object along the belt, and Arrange does "
                   "not reserve that space. Leave room between objects."),
                 "leading_brim_length");
    } else {
        // "Leading edge only" describes where a part meets a moving belt, so it has no
        // meaning on a fixed bed.  Brim.cpp prints it as an ordinary outer brim rather
        // than silently producing nothing; say so.
        for (const PrintObject *object : m_objects)
            if (object->config().brim_type == btLeadingEdgeOnly)
                warn(L("\"Leading edge only\" brim applies to belt printers. On this printer it is "
                       "printed as an ordinary outer brim."),
                     "brim_type", object->model_object());
    }

    // Orca: a gradient mixed filament only renders its gradient with "Mixed color sublayer" on;
    // without it ToolOrdering::resolve_mixed_filaments prints one whole component per layer and
    // the gradient is dropped silently. extruders() already covers painting, height ranges,
    // per-feature filament ids and supports, and still lists mixed slots under their own id here.
    if (!m_config.enable_mixed_color_sublayer.value) {
        const auto &is_mixed = m_config.filament_is_mixed.values;
        const auto &gradient = m_config.filament_mixed_gradient.values;
        if (std::any_of(extruders.begin(), extruders.end(), [&](unsigned int e) {
                return e < is_mixed.size() && is_mixed[e] && e < gradient.size() && gradient[e]; }))
            warn(L("A gradient mixed filament is used, but 'Mixed color sublayer' is disabled. The gradient will not be printed."),
                 "enable_mixed_color_sublayer");
    }

    if (nozzles < 2 && extruders.size() > 1) {
        auto ret = check_multi_filament_valid(*this);
        if (!ret.string.empty())
        {
            ret.type = STRING_EXCEPT_FILAMENTS_DIFFERENT_TEMP;
            if (ret.is_warning) {
                add_warning(ret);
            }else
                return ret;
        }
    }

    if (m_config.print_sequence == PrintSequence::ByObject && (m_objects.size() > 1 || m_objects[0]->instances().size() > 1)) {
        if (m_config.timelapse_type == TimelapseType::tlSmooth)
            return {L("Smooth mode of timelapse is not supported when \"by object\" sequence is enabled.")};

        if (m_config.enable_wrapping_detection) {
            StringObjectException clumping_detection_setting_err;
            clumping_detection_setting_err.string = L("Clumping detection is not supported when \"by object\" sequence is enabled.");
            clumping_detection_setting_err.opt_key = "enable_wrapping_detection";
            return clumping_detection_setting_err;
        }

        //BBS: refine seq-print validation logic
        StringObjectException order_warning;
        auto ret = sequential_print_clearance_valid(*this, collison_polygons, height_polygons, &order_warning);
        if (!ret.string.empty()) {
            ret.type = STRING_EXCEPT_OBJECT_COLLISION_IN_SEQ_PRINT;
            return ret;
        }
        if (!order_warning.string.empty())
            add_warning(order_warning);
    }
    else {
        //BBS
        StringObjectException layer_warning;
        auto ret = layered_print_cleareance_valid(*this, &layer_warning);
        if (!ret.string.empty()) {
            ret.type = STRING_EXCEPT_OBJECT_COLLISION_IN_LAYER_PRINT;
            return ret;
        }
        if (!layer_warning.string.empty())
            add_warning(layer_warning);

        // Orca: a compacted prime tower drags the nozzle back down to the plate on every toolchange, so
        // tall objects collide with it much like they do in sequential printing. Checking it here rather
        // than only during slicing is what lets the plater show the collision area and the height limit
        // while the plate is still being arranged.
        ret = compacted_wipe_tower_clearance_valid(*this, collison_polygons, height_polygons);
        if (!ret.string.empty()) {
            ret.type = STRING_EXCEPT_OBJECT_COLLISION_IN_LAYER_PRINT;
            return ret;
        }
    }

    if (m_config.belt_printer.value && m_config.enable_belt_purge_tower.value
        && m_config.print_sequence == PrintSequence::ByObject
        && extruders.size() > 1) {
        StringObjectException warningtemp;
        warningtemp.string     = L("The belt purge tower is not generated in \"By object\" print sequence; "
                                   "filament changes will not be purged.");
        warningtemp.opt_key    = "enable_belt_purge_tower";
        warningtemp.is_warning = true;
        add_warning(warningtemp);
    }

    // The purge tower is a model object the GUI creates and sizes; libslic3r only purges
    // into one that exists. A project sliced without it (the CLI on a project saved before
    // the tower was generated) changes filament with nowhere to purge.
    if (m_config.belt_printer.value && m_config.enable_belt_purge_tower.value
        && m_config.print_sequence != PrintSequence::ByObject
        && ! m_config.spiral_mode.value && this->object_extruders().size() > 1 && ! this->has_belt_purge_tower()) {
        StringObjectException warningtemp;
        warningtemp.string     = L("The belt purge tower is enabled but the project has no purge tower object; "
                                   "filament changes will not be purged. Open the project in the application "
                                   "to generate the tower.");
        warningtemp.opt_key    = "enable_belt_purge_tower";
        warningtemp.is_warning = true;
        add_warning(warningtemp);
    }

    if (m_config.belt_printer.value && m_config.enable_belt_purge_tower.value) {
        const size_t prism_count = std::count_if(m_objects.begin(), m_objects.end(), [](const PrintObject *object) {
            return object->config().belt_purge_tower_object.value;
        });
        if (prism_count > 1)
            return {L("The project contains multiple managed belt purge towers. Reload the plate or toggle the belt purge tower off and on to regenerate it.")};
    }

    if (m_precise_z_height_overridden)
        // TRN "Precise Z height" is a print setting, "prime tower" the tower that purges the nozzle between filaments.
        warn(L("Precise Z height is not applied: with the prime tower, objects of different heights that use variable layer height have to share their layers."), "precise_z_height");
    else if (m_config.enable_prime_tower) {
        for (const PrintObject* object : m_objects) {
            if (object->config().precise_z_height.value) {
                warn(L("Enabling both precise Z height and the prime tower may cause slicing errors."), "precise_z_height");
                break;
            }
        }
    } else {
        if (m_config.enable_wrapping_detection)
            warn(L("A prime tower is required for clumping detection; otherwise, there may be flaws on the model."), "enable_prime_tower");
    }

    if (this->has_spiral_mode()) {
        size_t total_copies_count = 0;
        for (const PrintObject* object : m_objects)
            total_copies_count += object->instances().size();
        const char *spiral_opt_key = m_config.spiral_mode ? "spiral_mode" : "range_spiral_mode";
        // #4043
        if (total_copies_count > 1 && m_config.print_sequence != PrintSequence::ByObject)
            return {L("Please select \"By object\" print sequence to print multiple objects in spiral vase mode."), nullptr, spiral_opt_key};
        // A mixed (virtual) filament always resolves to multiple physical components, which
        // spiral vase cannot print.
        const auto &is_mixed = m_config.filament_is_mixed.values;
        if (m_config.spiral_mode) for (const PrintObject *object : m_objects) {
            std::vector<unsigned int> used_filament_ids;
            if (! append_painted_everywhere_extruders(object->config(), *object->model_object(), used_filament_ids))
                used_filament_ids = object->object_extruders();
            sort_remove_duplicates(used_filament_ids);
            if (used_filament_ids.size() > 1 ||
                std::any_of(used_filament_ids.begin(), used_filament_ids.end(), [&is_mixed](unsigned int filament_id) {
                    return filament_id < is_mixed.size() && is_mixed[filament_id];
                }))
                return {L("Spiral (vase) mode does not work when an object contains more than one material."), nullptr, "spiral_mode"};
            // Enabling spiral vase mode in the GUI resets these keys in the global config only, so an object,
            // part or height range can still override them. Layers with infill or more than one wall are
            // printed without spiralizing.
            for (const PrintRegion &region : object->all_regions()) {
                const PrintRegionConfig &cfg = region.config();
                const char *opt_key = cfg.sparse_infill_density.value > 0. ? "sparse_infill_density" :
                                      cfg.wall_loops.value > 1             ? "wall_loops" :
                                      cfg.top_shell_layers.value > 0       ? "top_shell_layers" : nullptr;
                if (opt_key != nullptr) {
                    // TRN %1% is the object name.
                    warn(Slic3r::format(_u8L("Spiral vase mode needs no sparse infill, one wall loop and no top shell layers, "
                                             "but the object %1% uses other values, so it will not print as a continuous spiral."),
                                        object->model_object()->name),
                         opt_key, object);
                    break;
                }
            }
        }
        if (!m_config.spiral_mode)
            if (StringObjectException err = validate_range_spiral_vase_regions(*this); !err.string.empty())
                return err;
    }

    for (const PrintObject *object : m_objects)
        for (const PrintRegion &region : object->all_regions()) {
            const PrintRegionConfig &cfg = region.config();
            if (cfg.sparse_infill_strategy.value == InfillStrategy::Crossing && cfg.fill_multiline.value > 3 &&
                has_infill_strategy(cfg.sparse_infill_pattern.value) && cfg.sparse_infill_density.value > 0. &&
                cfg.sparse_infill_density.value < 100.) {
                // TRN %1% is the object name.
                warn(Slic3r::format(_u8L("The sparse infill of the object %1% uses the Crossing strategy with more than 3 lines. "
                                         "Its walls overlap over a large area at every crossing, which can over-extrude there "
                                         "and make the nozzle scrape the infill. Use the Non-crossing strategy or fewer lines."),
                                    object->model_object()->name),
                     "sparse_infill_strategy", object);
                break;
            }
        }

    // Cache of layer height profiles for checking:
    // 1) Whether all layers are synchronized if printing with wipe tower and / or unsynchronized supports.
    // 2) Whether layer height is constant for Organic supports.
    // 3) Whether build volume Z is not violated.
    std::vector<std::vector<coordf_t>> layer_height_profiles;
    auto layer_height_profile = [this, &layer_height_profiles](const size_t print_object_idx) -> const std::vector<coordf_t>& {
        const PrintObject       &print_object = *m_objects[print_object_idx];
        if (layer_height_profiles.empty())
            layer_height_profiles.assign(m_objects.size(), std::vector<coordf_t>());
        std::vector<coordf_t>   &profile      = layer_height_profiles[print_object_idx];
        if (profile.empty())
            PrintObject::update_layer_height_profile(*print_object.model_object(), print_object.slicing_parameters(), profile);
        return profile;
    };

    // Checks that the print does not exceed the max print height.
    // For belt printers the slicing-frame Z spans the sheared X-length and
    // is not comparable to printable_height (which is gantry clearance in the
    // build-volume frame).  Compare against the model's pre-shear Z instead,
    // mirroring the bbox computed in PrintObject::update_slicing_parameters.
    // The machine-frame transform only changes how that height is written to
    // G-code, not how much room there is under the gantry.
    const bool belt_printer = this->config().belt_printer.value;
    const double shrinkage_compensation_z = this->shrinkage_compensation().z();
    for (size_t print_object_idx = 0; print_object_idx < m_objects.size(); ++ print_object_idx) {
        const PrintObject &print_object = *m_objects[print_object_idx];

        double effective_max_z       = 0;
        bool   last_layer_below_max  = false;
        bool   have_height           = false;

        if (belt_printer) {
            const double raw_z = print_object.model_object()->max_z();
            effective_max_z = raw_z;
            have_height     = raw_z > 0;
        } else {
            //FIXME It is quite expensive to generate object layers just to get the print height!
            auto layers = generate_object_layers(print_object.slicing_parameters(), layer_height_profile(print_object_idx), print_object.precise_z_height());
            if (!layers.empty()) {
                // The object layers start above the raft.
                const double raft_z  = print_object.slicing_parameters().object_print_z_min;
                effective_max_z      = raft_z + layers.back();
                last_layer_below_max = layers.size() >= 2 &&
                    raft_z + 0.5 * (layers[layers.size() - 2] + layers.back()) <= this->config().printable_height + EPSILON;
                have_height          = true;
            }
        }

        if (!have_height)
            continue;

        // The layers of a regular printer already carry the Z shrinkage compensation, the belt height does not.
        const double compensated_max_z   = belt_printer ? effective_max_z * shrinkage_compensation_z : effective_max_z;
        const double uncompensated_max_z = belt_printer ? effective_max_z : print_object.slicing_parameters().object_print_z_uncompensated_max;
        if (shrinkage_compensation_z != 1. && compensated_max_z > this->config().printable_height + EPSILON &&
            uncompensated_max_z <= this->config().printable_height + EPSILON) {
            // The object exceeds the maximum build volume height because of shrinkage compensation.
            return StringObjectException{
                Slic3r::format(_u8L("While the object %1% itself fits the build volume, it exceeds the maximum build volume height because of material shrinkage compensation."), print_object.model_object()->name),
                print_object.model_object(),
                ""
            };
        } else if (compensated_max_z > this->config().printable_height + EPSILON) {
            return StringObjectException{
                last_layer_below_max ?
                Slic3r::format(_u8L("While the object %1% itself fits the build volume, its last layer exceeds the maximum build volume height."), print_object.model_object()->name) +
                " " + _u8L("You might want to reduce the size of your model or change current print settings and retry.") :
                Slic3r::format(_u8L("The object %1% exceeds the maximum build volume height."), print_object.model_object()->name),
                print_object.model_object(),
                ""
            };
        }
    }

    // Custom layering is not allowed for tree supports as of now.
    for (size_t print_object_idx = 0; print_object_idx < m_objects.size(); ++ print_object_idx)
        if (const PrintObject &print_object = *m_objects[print_object_idx];
            print_object.has_support_material() && is_tree(print_object.config().support_type.value) && (print_object.config().support_style.value == smsTreeOrganic || 
                // Orca: use organic as default
                print_object.config().support_style.value == smsDefault) &&
            print_object.model_object()->has_custom_layering()) {
            if (const std::vector<coordf_t> &layers = layer_height_profile(print_object_idx); ! layers.empty())
                if (! check_object_layers_fixed(print_object.slicing_parameters(), layers))
                    return {_u8L("Variable layer height is not supported with Organic supports.") };
        }

    // The brim filament is a physical tool. The GUI hides mixed slots from the option; this guards loaded projects and the CLI.
    for (const PrintObject *object : m_objects)
        if (const int brim_filament = object->config().brim_filament_id.value; brim_filament > 0 &&
            size_t(brim_filament - 1) < m_config.filament_is_mixed.values.size() && m_config.filament_is_mixed.values[brim_filament - 1])
            return { L("The brim filament cannot be a mixed filament."), object, "brim_filament_id" };

    if ((this->has_wipe_tower() || this->has_belt_purge_tower()) && ! m_objects.empty()) {
        // Orca: wipe_tower_filament (issue #10971) is inserted into the tool order after
        // resolve_mixed_filaments has expanded every mixed (virtual) slot, so a mixed slot here
        // would reach the G-code as a tool change to a slot no nozzle carries. The GUI hides
        // mixed slots from the option; this guards loaded projects and the CLI.
        if (this->has_wipe_tower() && m_config.wipe_tower_filament > 0) {
            const auto  &is_mixed = m_config.filament_is_mixed.values;
            const size_t wipe_idx = size_t(m_config.wipe_tower_filament - 1);
            if (wipe_idx < is_mixed.size() && is_mixed[wipe_idx])
                return { L("The wipe tower filament cannot be a mixed filament."), nullptr, "wipe_tower_filament" };
        }

        // Make sure all extruders use same diameter filament and have the same nozzle diameter
        // EPSILON comparison is used for nozzles and 10 % tolerance is used for filaments
        double first_nozzle_diam = nozzle_diameter_for_filament(m_config, int(extruders.front()) + 1, false);
        double first_filament_diam = m_config.filament_diameter.get_at(extruders.front());
        for (const auto& extruder_idx : extruders) {
            double nozzle_diam = nozzle_diameter_for_filament(m_config, int(extruder_idx) + 1, false);
            double filament_diam = m_config.filament_diameter.get_at(extruder_idx);
            if (nozzle_diam - EPSILON > first_nozzle_diam || nozzle_diam + EPSILON < first_nozzle_diam
                || std::abs((filament_diam - first_filament_diam) / first_filament_diam) > 0.1) {
                // return { L("Different nozzle diameters and different filament diameters may not work well when prime tower is enabled. It's very experimental, please proceed with caucious.") };
                    warn(L("Different nozzle diameters and different filament diameters may not work well when the prime tower is enabled. It's very experimental, so please proceed with caution."), "nozzle_diameter");
                    break;
                }
        }

        // The following two constraints come from the classic wipe tower G-code
        // generator; purging into the belt purge prism uses normal object
        // extrusions and does not need them.
        if (this->has_wipe_tower()) {
            if (! m_config.use_relative_e_distances)
                return { L("The Wipe Tower is currently only supported with the relative extruder addressing (use_relative_e_distances=1).") };

            if (m_config.ooze_prevention && m_config.single_extruder_multi_material)
                return {L("Ooze prevention is only supported with the wipe tower when 'single_extruder_multi_material' is off.")};
        }

#if 0
        if (m_config.gcode_flavor != gcfRepRapSprinter && m_config.gcode_flavor != gcfRepRapFirmware &&
            m_config.gcode_flavor != gcfRepetier && m_config.gcode_flavor != gcfMarlinLegacy && m_config.gcode_flavor != gcfMarlinFirmware)
            return { L("The prime tower is currently only supported for the Marlin, RepRap/Sprinter, RepRapFirmware and Repetier G-code flavors.")};

        if ((m_config.print_sequence == PrintSequence::ByObject) && extruders.size() > 1)
            return { L("A prime tower is not supported in \u201cBy object\u201d print."), nullptr, "enable_prime_tower" };

        // BBS: When prime tower is on, object layer and support layer must be aligned. So support gap should be multiple of object layer height.
        for (size_t i = 0; i < m_objects.size(); i++) {
            const PrintObject* object = m_objects[i];
            const SlicingParameters& slicing_params = object->slicing_parameters();
            if (object->config().adaptive_layer_height) {
                return  { L("A prime tower is not supported when adaptive layer height is on. It requires that all objects have the same layer height."), object, "adaptive_layer_height" };
            }

            if (!object->config().enable_support)
                continue;

            double gap_layers = slicing_params.gap_object_support / slicing_params.layer_height;
            if (gap_layers - (int)gap_layers > EPSILON) {
                return {L("A prime tower requires any \u201csupport gap\u201d to be a multiple of layer height."), object};
            }
        }
#endif

        // Orca: the objects only have to share their layers when the tower is printed. When that depends on
        // the support slicing generates, _make_wipe_tower() checks it once the tool changes are known.
        if (m_objects.size() > 1 && (this->has_belt_purge_tower() || this->wipe_tower_certain_before_slicing()))
            if (StringObjectException error = this->validate_wipe_tower_layering(); ! error.string.empty())
                return error;
    }

	{
		// Find the smallest used nozzle diameter and the number of unique nozzle diameters.
		double min_nozzle_diameter = std::numeric_limits<double>::max();
		double max_nozzle_diameter = 0;
		for (unsigned int extruder_id : extruders) {
			double dmr = m_config.multi_nozzle_diameter_mode.value ? double(nozzle_diameter_for_filament(m_config, extruder_id + 1)) :
                m_config.nozzle_diameter.get_at(extruder_id);
			min_nozzle_diameter = std::min(min_nozzle_diameter, dmr);
			max_nozzle_diameter = std::max(max_nozzle_diameter, dmr);
		}

        // BBS: remove L()
#if 0
        // We currently allow one to assign extruders with a higher index than the number
        // of physical extruders the machine is equipped with, as the Printer::apply() clamps them.
        unsigned int total_extruders_count = m_config.nozzle_diameter.size();
        for (const auto& extruder_idx : extruders)
            if ( extruder_idx >= total_extruders_count )
                return {L("One or more object were assigned an extruder that the printer does not have.")};
#endif

        auto validate_extrusion_width = [this, min_nozzle_diameter, max_nozzle_diameter](const ConfigBase &config, const char *opt_key, double layer_height, std::string &err_msg) -> bool {
            double extrusion_width_min = config.get_abs_value(opt_key, min_nozzle_diameter);
            double extrusion_width_max = config.get_abs_value(opt_key, max_nozzle_diameter);
            if (m_config.multi_nozzle_diameter_mode.value) {
                // The widths are authored for the process preset's nozzle and scale to the nozzle printing them.
                const auto &width = *config.option<ConfigOptionFloatOrPercent>(opt_key);
                const float preset = float(primary_nozzle_diameter(m_full_print_config));
                extrusion_width_min = Flow::extrusion_width_for_nozzle(width, preset, float(min_nozzle_diameter), true);
                extrusion_width_max = Flow::extrusion_width_for_nozzle(width, preset, float(max_nozzle_diameter), true);
            }
            if (extrusion_width_min == 0) {
                // Default "auto-generated" extrusion width is always valid.
            } else if (extrusion_width_min <= layer_height) {
                    err_msg = L("Line width too small");
                    return false;
                } else if (extrusion_width_max > max_nozzle_diameter * MAX_LINE_WIDTH_MULTIPLIER) {
                err_msg = L("Line width too large");
				return false;
			}
			return true;
		};
        for (PrintObject *object : m_objects) {
            if (object->has_support_material()) {
                // BBS: remove useless logics and L()
#if 0
				if ((object->config().support_filament == 0 || object->config().support_interface_filament == 0) && max_nozzle_diameter - min_nozzle_diameter > EPSILON) {
                    // The object has some form of support and either support_filament or support_interface_filament
                    // will be printed with the current tool without a forced tool change. Play safe, assert that all object nozzles
                    // are of the same diameter.
                    return {L("Printing with multiple extruders of differing nozzle diameters. "
                           "If support is to be printed with the current filament (support_filament == 0 or support_interface_filament == 0), "
                           "all nozzles have to be of the same diameter."), object, "support_filament"};
                }
#endif

                // BBS
#if 0
                if (this->has_wipe_tower() && object->config().independent_support_layer_height) {
                    return {L("A prime tower requires that support has the same layer height as the object."), object, "support_filament"};
                }
#endif

                // Prusa: Fixing crashes with invalid tip diameter or branch diameter
                // https://github.com/prusa3d/PrusaSlicer/commit/96b3ae85013ac363cd1c3e98ec6b7938aeacf46d
                if (is_tree(object->config().support_type.value)) {
                    if (object->config().support_style == smsTreeOrganic ||
                        // Orca: use organic as default
                        object->config().support_style == smsDefault) {

                        // Orca: check the support wall count and the base pattern
                        if (object->config().tree_support_wall_count > 1 &&
                            object->config().support_base_pattern != SupportMaterialPattern::smpNone &&
                            object->config().support_base_pattern != SupportMaterialPattern::smpDefault)
                            warn(L("For Organic supports, two walls are supported only with the Hollow/Default base pattern."), "support_base_pattern");

                        // Orca: check if the Lightning base pattern selected
                        if (object->config().support_base_pattern == SupportMaterialPattern::smpLightning)
                            warn(L("The Lightning base pattern is not supported by this support type; Rectilinear will be used instead."), "support_base_pattern");

                        float extrusion_width = std::min(
                            support_material_flow(object).width(),
                            support_material_interface_flow(object).width());
                        if (object->config().tree_support_tip_diameter < extrusion_width - EPSILON)
                            return { L("Organic support tree tip diameter must not be smaller than support material extrusion width."), object, "tree_support_tip_diameter" };
                        if (object->config().tree_support_branch_diameter_organic < 2. * extrusion_width - EPSILON)
                            return { L("Organic support branch diameter must not be smaller than 2x support material extrusion width."), object, "tree_support_branch_diameter_organic" };
                        if (object->config().tree_support_branch_diameter_organic < object->config().tree_support_tip_diameter)
                            return { L("Organic support branch diameter must not be smaller than support tree tip diameter."), object, "tree_support_branch_diameter_organic" };
                    }
                } else if (object->config().support_base_pattern == SupportMaterialPattern::smpLightning) {
                    // Orca: check if the Lightning base pattern selected
                    warn(L("The Lightning base pattern is not supported by this support type; Rectilinear will be used instead."), "support_base_pattern");
                } else if (object->config().support_base_pattern == SupportMaterialPattern::smpNone) {
                    // Orca: check if the Hollow base pattern selected
                    warn(L("The Hollow base pattern is not supported by this support type; Rectilinear will be used instead."), "support_base_pattern");
                }
            }

            // Do we have custom support data that would not be used?
            // Notify the user in that case.
            if (! object->has_support()) {
                for (const ModelVolume* mv : object->model_object()->volumes) {
                    bool has_enforcers = mv->is_support_enforcer() ||
                        (mv->is_model_part() && mv->supported_facets.has_facets(*mv, EnforcerBlockerType::ENFORCER));
                    if (has_enforcers) {
                        warn(L("Support enforcers are used but support is not enabled. Please enable support."), "", object);
                        break;
                    }
                }
            }

            // The heights the object is sliced at: the grid step of multi-diameter mode, or the band of the one nozzle.
            const SlicingParameters &object_slicing_params = object->slicing_parameters();
            double initial_layer_print_height = object_slicing_params.to_base_layer_height(m_config.initial_layer_print_height.value);
            double first_layer_min_nozzle_diameter;
            if (object->has_raft()) {
                // if we have raft layers, only support material extruder is used on first layer
                size_t first_layer_extruder = object->config().raft_layers == 1
                    ? object->config().support_interface_filament-1
                    : object->config().support_filament-1;
                first_layer_min_nozzle_diameter = (first_layer_extruder == size_t(-1)) ?
                    min_nozzle_diameter :
                    nozzle_diameter_for_filament(m_config, int(first_layer_extruder) + 1, false);
            } else {
                // if we don't have raft layers, any nozzle diameter is potentially used in first layer
                first_layer_min_nozzle_diameter = min_nozzle_diameter;
            }
            if (initial_layer_print_height > first_layer_min_nozzle_diameter)
                return {L("Layer height cannot exceed nozzle diameter."), object, "initial_layer_print_height"};

            // validate layer_height
            double layer_height = object_slicing_params.to_base_layer_height(object->config().layer_height.value);
            if (layer_height > min_nozzle_diameter)
                return {L("Layer height cannot exceed nozzle diameter."), object, "layer_height"};

            // Validate extrusion widths.
            std::string err_msg;
            if (!validate_extrusion_width(object->config(), "line_width", layer_height, err_msg))
            	return {err_msg, object, "line_width"};
            if (object->has_support() || object->has_raft()) {
                if (!validate_extrusion_width(object->config(), "support_line_width", layer_height, err_msg))
                    return {err_msg, object, "support_line_width"};
            }
            for (const char *opt_key : { "inner_wall_line_width", "outer_wall_line_width", "sparse_infill_line_width", "internal_solid_infill_line_width", "top_surface_line_width"})
				for (const PrintRegion &region : object->all_regions())
                    if (!validate_extrusion_width(region.config(), opt_key, layer_height, err_msg))
		            	return  {err_msg, object, opt_key};
            // Only the Locked Zag sparse infill prints skin and skeleton lines.
            for (const PrintRegion &region : object->all_regions())
                if (region.config().sparse_infill_pattern == ipLockedZag)
                    for (const char *opt_key : { "skin_infill_line_width", "skeleton_infill_line_width" })
                        if (!validate_extrusion_width(region.config(), opt_key, layer_height, err_msg))
                            return {err_msg, object, opt_key};

            const bool allow_thin_bridge_width = object->config().thick_bridges && object->config().thick_internal_bridges;
            for (const PrintRegion &region : object->all_regions()) {
                const auto &bridge_width_opt = region.config().bridge_line_width;
                for (FlowRole bridge_role : { frPerimeter, frInfill, frSolidInfill, frTopSolidInfill }) {
                    const double nozzle_diameter = nozzle_diameter_for_filament(m_config, region.extruder(bridge_role), this->filament_map_assigns_tools());
                    const double bridge_width    = bridge_width_opt.get_abs_value(nozzle_diameter);
                    if (bridge_width <= 0.)
                        continue;
                    if (bridge_width > nozzle_diameter) {
                        err_msg = L("Bridge line width must not exceed nozzle diameter");
                        return { err_msg, object, "bridge_line_width" };
                    }
                    // A bridge as wide as the layer is tall is a round strand, the same as a thick bridge.
                    if (!allow_thin_bridge_width && bridge_width < layer_height) {
                        err_msg = L("Line width too small");
                        return { err_msg, object, "bridge_line_width" };
                    }
                }
            }
        }
    }

    // Orca: G92 E0 is not supported when using absolute extruder addressing
    // This check is modified from PrusaSlicer, the original author is Vojtech Bubnik
    // Orca: case‑sensitive match for exactly "G92 E0" (uppercase G and E only) 
    // because gcode is case sensitive and G92 e0 satisfies the regex but causes a slicing error
    // https://github.com/OrcaSlicer/OrcaSlicer/issues/13927

	    // Matches any case of "G92 E0" (original pattern)
    static const boost::regex regex_g92e0 {
        "^[ \\t]*[gG]92[ \\t]*[eE](0(\\.0*)?|\\.0+)[ \\t]*(;.*)?$"
    };
    // Matches only the exact uppercase "G92 E0"
    static const boost::regex regex_g92e0_correct {
        "^[ \\t]*G92[ \\t]*E(0(\\.0*)?|\\.0+)[ \\t]*(;.*)?$"
    };

    const bool before_has_g92_any = boost::regex_search(
        m_config.before_layer_change_gcode.value, regex_g92e0);
    const bool layer_has_g92_any  = boost::regex_search(
        m_config.layer_change_gcode.value, regex_g92e0);

    if (m_config.use_relative_e_distances) {
        // Relative mode: "G92 E0" is required to reset extruder position.
        const bool before_has_g92_exact = boost::regex_search(
            m_config.before_layer_change_gcode.value, regex_g92e0_correct);
        const bool layer_has_g92_exact  = boost::regex_search(
            m_config.layer_change_gcode.value, regex_g92e0_correct);

        // Wrong case found?
        if (before_has_g92_any && !before_has_g92_exact)
            return {L("\"G92 E0\" was found in before_layer_change_gcode, but the G or E are not uppercase. "
                      "Please change them to the exact uppercase \"G92 E0\"."),
                    nullptr, "before_layer_change_gcode"};
        if (layer_has_g92_any && !layer_has_g92_exact)
            return {L("\"G92 E0\" was found in layer_change_gcode, but the G or E are not uppercase. "
                      "Please change them to the exact uppercase \"G92 E0\"."),
                    nullptr, "layer_change_gcode"};

        // Only Marlin flavours need the reset; BBL printers do not.
        if ((m_config.gcode_flavor == gcfMarlinLegacy || m_config.gcode_flavor == gcfMarlinFirmware) &&
            !is_BBL_printer() &&
            !before_has_g92_exact && !layer_has_g92_exact)
            return {L("Relative extruder addressing requires resetting the extruder position at each layer to "
                      "prevent loss of floating point accuracy. Add \"G92 E0\" to layer_gcode."),
                    nullptr, "before_layer_change_gcode"};
    } else {
        // Absolute mode: any occurrence of "G92 E0" is incompatible.
        if (before_has_g92_any)
            return {L("\"G92 E0\" was found in before_layer_change_gcode, which is incompatible with absolute extruder "
                      "addressing."),
                    nullptr, "before_layer_change_gcode"};
        if (layer_has_g92_any)
            return {L("\"G92 E0\" was found in layer_change_gcode, which is incompatible with absolute extruder "
                      "addressing."),
                    nullptr, "layer_change_gcode"};
	}

    const ConfigOptionDef* bed_type_def = print_config_def.get("curr_bed_type");
    assert(bed_type_def != nullptr);

    // ORCA: a bed temperature of 0 marks the plate type as unsupported, but other printers also use it for an unheated bed
    if (is_BBL_printer() || m_config.support_multi_bed_types.value) {
	    const t_config_enum_values* bed_type_keys_map = bed_type_def->enum_keys_map;
	    const ConfigOptionInts* bed_temp_opt = m_config.option<ConfigOptionInts>(get_bed_temp_key(m_config.curr_bed_type));
	    for (unsigned int extruder_id : extruders) {
	        int curr_bed_temp = bed_temp_opt->get_at(extruder_id);
	        if (curr_bed_temp == 0 && bed_type_keys_map != nullptr) {
	            std::string bed_type_name;
	            for (auto item : *bed_type_keys_map) {
	                if (item.second == m_config.curr_bed_type) {
	                    bed_type_name = item.first;
	                    break;
	                }
	            }

	            StringObjectException except;
	            except.string = Slic3r::format(L("Plate %d: %s does not support filament %s"), this->get_plate_index() + 1, L(bed_type_name), extruder_id + 1);
	            except.string += "\n";
	            except.type   = STRING_EXCEPT_FILAMENT_NOT_MATCH_BED_TYPE;
	            except.params.push_back(std::to_string(this->get_plate_index() + 1));
	            except.params.push_back(L(bed_type_name));
	            except.params.push_back(std::to_string(extruder_id+1));
	            except.object = nullptr;
	            if (is_BBL_printer())
	                return except;
	            add_warning(std::move(except));
	        }
	    }
    }

    // check if print speed/accel/jerk is higher than the maximum speed of the printer
    if (warnings) {
        // The motion-ability checks are mutually exclusive (gated on warning_key), so collect the
        // single one that fires into a local and push it once - separate from the precise-wall and
        // shrinkage warnings below.
        StringObjectException motion_warning;
        try {
            auto check_extruder = [&](const int extruder_id) {
                auto check_motion_ability_object_setting = [&](const std::vector<std::string>& keys_to_check, double limit) -> std::string {
                    std::string warning_key;
                    for (const auto& key : keys_to_check) {
                        if (m_default_object_config.get_abs_value_at(key, extruder_id) > limit) {
                            warning_key = key;
                            break;
                        }
                    }
                    return warning_key;
                };
                auto check_motion_ability_region_setting = [&](const std::vector<std::string>& keys_to_check, double limit) -> std::string {
                    std::string warning_key;
                    for (const auto& key : keys_to_check) {
                        if (m_default_region_config.get_abs_value_at(key, extruder_id) > limit) {
                            warning_key = key;
                            break;
                        }
                    }
                    return warning_key;
                };
                std::string warning_key;

                const auto max_junction_deviation = m_config.machine_max_junction_deviation.values[0]; // TODO: fix this
                const bool ignore_jerk_validation = m_config.gcode_flavor == gcfMarlinFirmware && max_junction_deviation > 0;

                // check jerk
                if (!ignore_jerk_validation) {
                    if (m_default_object_config.default_jerk.get_at(extruder_id) == 1 || m_default_object_config.outer_wall_jerk.get_at(extruder_id) == 1 ||
                        m_default_object_config.inner_wall_jerk.get_at(extruder_id) == 1) {
                       motion_warning.string = L("Setting the jerk speed too low could lead to artifacts on curved surfaces");
                       if (m_default_object_config.outer_wall_jerk.get_at(extruder_id) == 1)
                            warning_key = "outer_wall_jerk";
                       else if (m_default_object_config.inner_wall_jerk.get_at(extruder_id) == 1)
                            warning_key = "inner_wall_jerk";
                       else
                            warning_key = "default_jerk";

                       motion_warning.opt_key = warning_key;
                    }

                    if (warning_key.empty() && m_default_object_config.default_jerk.get_at(extruder_id) > 0) {
                       std::vector<std::string> jerk_to_check = {"default_jerk",     "outer_wall_jerk",    "inner_wall_jerk", "infill_jerk",
                                                                 "top_surface_jerk", "initial_layer_jerk", "travel_jerk"};
                       const auto               max_jerk = std::min(m_config.machine_max_jerk_x.values[0], m_config.machine_max_jerk_y.values[0]);
                       warning_key.clear();
                       warning_key = check_motion_ability_object_setting(jerk_to_check, max_jerk);
                       if (!warning_key.empty()) {
                            motion_warning.string = L(
                                "The jerk setting exceeds the printer's maximum jerk (machine_max_jerk_x/machine_max_jerk_y).\n"
                                "Orca will automatically cap the jerk speed to ensure it doesn't surpass the printer's capabilities.\n"
                                "You can adjust the maximum jerk setting in your printer's configuration to get higher speeds.");
                            motion_warning.opt_key = warning_key;
                       }
                    }
                }

                // Check junction deviation
                // Orca: Only marlin FW supports max junction deviation. Dont display warning if firmware is not supporting it.
                const bool support_max_junction_deviation = ( m_config.gcode_flavor == gcfMarlinFirmware);
                if (warning_key.empty() && m_default_object_config.default_junction_deviation.get_at(extruder_id) > max_junction_deviation && support_max_junction_deviation) {
                    motion_warning.string  = L( "Junction deviation setting exceeds the printer's maximum value (machine_max_junction_deviation).\n"
                                          "Orca will automatically cap the junction deviation to ensure it doesn't surpass the printer's capabilities.\n"
                                          "You can adjust the machine_max_junction_deviation value in your printer's configuration to get higher limits.");
                    motion_warning.opt_key = "default_junction_deviation";
                }
                
                // check acceleration
                const auto max_accel = m_config.machine_max_acceleration_extruding.values[0];
                if (warning_key.empty() && m_default_object_config.default_acceleration.get_at(extruder_id) > 0 && max_accel > 0) {
                   const bool support_travel_acc = (m_config.gcode_flavor == gcfRepetier || m_config.gcode_flavor == gcfMarlinFirmware ||
                                                    m_config.gcode_flavor == gcfRepRapFirmware);

                   std::vector<std::string> accel_to_check;
                   if (!support_travel_acc)
                        accel_to_check = {
                            "default_acceleration",
                            "inner_wall_acceleration",
                            "outer_wall_acceleration",
                            "bridge_acceleration",
                            "initial_layer_acceleration",
                            "sparse_infill_acceleration",
                            "internal_solid_infill_acceleration",
                            "top_surface_acceleration",
                            "travel_acceleration",
                        };
                   else
                        accel_to_check = {
                            "default_acceleration",
                            "inner_wall_acceleration",
                            "outer_wall_acceleration",
                            "bridge_acceleration",
                            "initial_layer_acceleration",
                            "sparse_infill_acceleration",
                            "internal_solid_infill_acceleration",
                            "top_surface_acceleration",
                        };
                   warning_key = check_motion_ability_object_setting(accel_to_check, max_accel);
                   if (!warning_key.empty()) {
                        motion_warning.string  = L("The acceleration setting exceeds the printer's maximum acceleration "
                                              "(machine_max_acceleration_extruding).\nOrca will "
                                              "automatically cap the acceleration speed to ensure it doesn't surpass the printer's "
                                              "capabilities.\nYou can adjust the "
                                              "machine_max_acceleration_extruding value in your printer's configuration to get higher speeds.");
                        motion_warning.opt_key = warning_key;
                   }
                   if (support_travel_acc) {
                        const auto max_travel = m_config.machine_max_acceleration_travel.values[0];
                        if (max_travel > 0) {
                            accel_to_check = {
                                "travel_acceleration",
                            };
                            warning_key = check_motion_ability_object_setting(accel_to_check, max_travel);
                            if (!warning_key.empty()) {
                                motion_warning.string = L(
                                    "The travel acceleration setting exceeds the printer's maximum travel acceleration "
                                    "(machine_max_acceleration_travel).\nOrca will "
                                    "automatically cap the travel acceleration speed to ensure it doesn't surpass the printer's "
                                    "capabilities.\nYou can adjust the "
                                    "machine_max_acceleration_travel value in your printer's configuration to get higher speeds.");
                                motion_warning.opt_key = warning_key;
                            }
                        }
                   }
                }

                // check speed
                // Orca: disable the speed check for now as we don't cap the speed
                // if (warning_key.empty()) {
                //    auto       speed_to_check = {"inner_wall_speed",  "outer_wall_speed", "sparse_infill_speed",   "internal_solid_infill_speed",
                //                                 "top_surface_speed", "bridge_speed",     "internal_bridge_speed", "gap_infill_speed"};
                //    const auto max_speed      = std::min(m_config.machine_max_speed_x.values[0], m_config.machine_max_speed_y.values[0]);
                //    warning_key.clear();
                //    warning_key = check_motion_ability_region_setting(speed_to_check, max_speed);
                //    if (warning_key.empty() && m_config.travel_speed > max_speed)
                //         warning_key = "travel_speed";
                //    if (!warning_key.empty()) {
                //         motion_warning.string = L(
                //             "The speed setting exceeds the printer's maximum speed (machine_max_speed_x/machine_max_speed_y).\nOrca will "
                //             "automatically cap the print speed to ensure it doesn't surpass the printer's capabilities.\nYou can adjust the "
                //             "maximum speed setting in your printer's configuration to get higher speeds.");
                //         motion_warning.opt_key = warning_key;
                //    }
                // }
            };
            check_extruder(0); // TODO: check used extruder variants

            // check wall sequence and precise outer wall
            if (m_default_region_config.precise_outer_wall && m_default_region_config.wall_sequence != WallSequence::InnerOuter)
                warn(L("The precise wall option will be ignored for outer-inner or inner-outer-inner wall sequences."), "precise_outer_wall");

            // check adaptive pressure advance model of every extruder variant column of the used filaments
            const std::vector<int> &self_index = m_config.filament_self_index.values;
            const size_t pa_columns = std::max(m_config.adaptive_pressure_advance_model.size(), size_t(extruders.back()) + 1);
            for (size_t column = 0; column < pa_columns; ++column) {
                // filament_self_index maps a column to its filament once the filament arrays hold one column per variant
                const unsigned int filament_id = self_index.size() == pa_columns ? self_index[column] - 1 : column;
                if (!std::binary_search(extruders.begin(), extruders.end(), filament_id))
                    continue;
                if (m_config.adaptive_pressure_advance.get_at(column) &&
                    m_config.enable_pressure_advance.get_at(column)) {

                    const std::string pa_model = m_config.adaptive_pressure_advance_model.get_at(column);
                    if (!AdaptivePAProcessor::adaptive_pa_model_has_measurements(pa_model)) {
                        warn(L("Adaptive pressure advance is enabled for one or more extruders, but no measurements have been entered in their Adaptive Pressure Advance model."),
                             "adaptive_pressure_advance_model");
                        break;
                    }
                    const std::string pa_error = AdaptivePAProcessor::validate_adaptive_pa_model(pa_model);
                    if (!pa_error.empty()) {
                        // TRN %1% is the filament number as shown in the filament list, starting from 1; %2% names the invalid line.
                        // one warning per filament, the notifications stack
                        warn(Slic3r::format(L("The Adaptive Pressure Advance model of filament %1% contains invalid values.\n%2%"), filament_id + 1, pa_error),
                             "adaptive_pressure_advance_model");
                    }
                }
            }

        } catch (std::exception& e) {
            BOOST_LOG_TRIVIAL(warning) << "Orca: validate motion ability failed: " << e.what() << std::endl;
        }
        if (!motion_warning.string.empty())
            add_warning(motion_warning);
    }
    for (const PrintObject *object : m_objects)
        for (size_t region_id = 0; region_id < object->num_printing_regions(); ++ region_id) {
            const PrintRegionConfig &config = object->printing_region(region_id).config();
            if (config.counterbore_hole_bridging == chbBridges && (config.bridge_pattern == ipContourConcentric || config.bridge_pattern == ipSpiralInset)) {
                warn(L("Partially bridged counterbore holes do not print well with the Contour Concentric and Spiral Inset external bridge patterns in most cases: "
                       "the loops run along the open side of each strip and leave small gaps. Auto, Rectilinear or One-way Rectilinear suit them better."),
                     "bridge_pattern", object);
                break;
            }
        }
    if (!this->has_same_shrinkage_compensations())
        warn(L("Filament shrinkage will not be used because filament shrinkage for the used filaments does not match."));
    return {};
}

#if 0
// the bounding box of objects placed in copies position
// (without taking skirt/brim/support material into account)
BoundingBox Print::bounding_box() const
{
    BoundingBox bb;
    for (const PrintObject *object : m_objects)
        for (const PrintInstance &instance : object->instances()) {
        	BoundingBox bb2(object->bounding_box());
        	bb.merge(bb2.min + instance.shift);
        	bb.merge(bb2.max + instance.shift);
        }
    return bb;
}

// the total bounding box of extrusions, including skirt/brim/support material
// this methods needs to be called even when no steps were processed, so it should
// only use configuration values
BoundingBox Print::total_bounding_box() const
{
    // get objects bounding box
    BoundingBox bb = this->bounding_box();

    // we need to offset the objects bounding box by at least half the perimeters extrusion width
    Flow perimeter_flow = m_objects.front()->get_layer(0)->get_region(0)->flow(frPerimeter);
    double extra = perimeter_flow.width/2;

    // consider support material
    if (this->has_support_material()) {
        extra = std::max(extra, SUPPORT_MATERIAL_MARGIN);
    }

    // consider brim and skirt
    if (m_config.brim_width.value > 0) {
        Flow brim_flow = this->brim_flow();
        extra = std::max(extra, m_config.brim_width.value + brim_flow.width/2);
    }
    if (this->has_skirt()) {
        int skirts = m_config.skirt_loops.value;
        if (skirts == 0 && this->has_infinite_skirt()) skirts = 1;
        Flow skirt_flow = this->skirt_flow();
        extra = std::max(
            extra,
            m_config.brim_width.value
                + m_config.skirt_distance.value
                + skirts * skirt_flow.spacing()
                + skirt_flow.width/2
        );
    }

    if (extra > 0)
        bb.offset(scale_(extra));

    return bb;
}
#endif

double Print::skirt_first_layer_height() const
{
    // A multi-diameter plate printing with a single diameter lays its first layer at that nozzle's height, which is
    // what the slicing parameters made of it. Every object shares it: resolve_single_diameter_layering_nozzle()
    // only picks a nozzle on which they do.
    if (m_single_diameter_layering_nozzle > EPSILON && ! m_objects.empty() && m_objects.front()->slicing_parameters().valid)
        return m_objects.front()->slicing_parameters().first_print_layer_height;
    // Multi-diameter mode slices the initial layer on the fine grid too (as Bambu Studio): the first grid step.
    if (this->uses_multiple_nozzle_diameters())
        return m_config.initial_layer_print_height.value / double(std::max(1, layer_grid_subdivision(m_full_print_config)));
    return m_config.initial_layer_print_height.value;
}

// Multi-diameter mode: first layer line width of the brim and the skirt on a nozzle, see PrintRegion::flow().
static Flow multi_diameter_first_layer_flow(const Print &print, ConfigOptionFloatOrPercent width, float nozzle_diameter, float height)
{
    if (uses_multi_nozzle_initial_layer_line_width(print.full_print_config(), true))
        width = ConfigOptionFloatOrPercent(multi_nozzle_initial_layer_line_width, false);
    // A band taller than the nozzle can print would end up with a negative spacing.
    if (nozzle_diameter > 0.f)
        height = std::min(height, float(adaptive_layer_height_range(nozzle_diameter).max_height));
    return Flow::new_from_config_width(frPerimeter, width, float(primary_nozzle_diameter(print.full_print_config())), nozzle_diameter, height, true);
}

Flow Print::multi_diameter_brim_flow(const PrintObject &object, unsigned int filament_id) const
{
    if (! this->uses_multiple_nozzle_diameters() || filament_id == 0 || object.object_brim_filament <= 0 ||
        object.object_brim_print_z < EPSILON)
        return this->brim_flow();
    ConfigOptionFloatOrPercent width = m_config.initial_layer_line_width;
    if (width.value <= 0)
        width = m_print_regions.front()->config().inner_wall_line_width;
    if (width.value <= 0)
        width = object.config().line_width;
    // The brim lies on the bed, so a brim printed at a merged band top is as tall as that band.
    return multi_diameter_first_layer_flow(*this, width, float(nozzle_diameter_for_filament(m_config, filament_id)), float(object.object_brim_print_z));
}

Flow Print::skirt_flow(unsigned int filament_id) const
{
    if (! multi_nozzle_diameter_mode_enabled(m_full_print_config) || filament_id == 0)
        return this->skirt_flow();
    ConfigOptionFloatOrPercent width = m_config.initial_layer_line_width;
    if (width.value <= 0)
        width = m_objects.empty() ? m_config.initial_layer_line_width : m_objects.front()->config().line_width;
    return multi_diameter_first_layer_flow(*this, width, float(nozzle_diameter_for_filament(m_config, filament_id)), float(this->skirt_first_layer_height()));
}

Flow Print::brim_flow() const
{
    ConfigOptionFloatOrPercent width = m_config.initial_layer_line_width;
    if (width.value <= 0)
        width = m_print_regions.front()->config().inner_wall_line_width;
    if (width.value <= 0)
        width = m_objects.front()->config().line_width;

    /* We currently use a random region's perimeter extruder.
       While this works for most cases, we should probably consider all of the perimeter
       extruders and take the one with, say, the smallest index.
       The same logic should be applied to the code that selects the extruder during G-code
       generation as well. */
    // A multi-diameter plate printing with a single diameter prints every brim with that nozzle. The first region's
    // wall filament may be painted over entirely, print nothing and carry another diameter.
    if (multi_nozzle_diameter_mode_enabled(m_full_print_config))
        return multi_diameter_first_layer_flow(*this, width,
            m_single_diameter_layering_nozzle > EPSILON ? float(m_single_diameter_layering_nozzle) :
                float(nozzle_diameter_for_filament(m_config, unsigned(m_print_regions.front()->config().outer_wall_filament_id.value))),
            float(this->skirt_first_layer_height()));
    const int brim_filament = m_objects.front()->config().brim_filament_id.value;
    return Flow::new_from_config_width(
        frPerimeter,
        // Flow::new_from_config_width takes care of the percent to value substitution
		width,
        (float)nozzle_diameter_for_filament(m_config, brim_filament > 0 ? brim_filament : m_print_regions.front()->config().outer_wall_filament_id.value, this->filament_map_assigns_tools()),
		(float)this->skirt_first_layer_height());
}

Flow Print::brim_flow(const PrintObject &object) const
{
    if (! this->uses_multiple_nozzle_diameters() || object.object_brim_filament <= 0 || object.object_brim_print_z < EPSILON)
        return this->brim_flow();
    ConfigOptionFloatOrPercent width = m_config.initial_layer_line_width;
    if (width.value <= 0)
        width = m_print_regions.front()->config().inner_wall_line_width;
    if (width.value <= 0)
        width = object.config().line_width;
    const int    brim_filament = object.config().brim_filament_id.value > 0 ? object.config().brim_filament_id.value : object.object_brim_filament;
    const float  nozzle        = float(nozzle_diameter_for_filament(m_config, brim_filament, this->filament_map_assigns_tools()));
    // The brim lies on the bed, so a brim printed at a merged band top is as tall as that band. A band taller than
    // the nozzle can print would end up with a negative spacing.
    const float  height        = std::min(float(object.object_brim_print_z), float(adaptive_layer_height_range(nozzle).max_height));
    return Flow::new_from_config_width(frPerimeter, Flow::width_for_nozzle(width, m_full_print_config), nozzle, height);
}

Flow Print::skirt_flow_for_filament(unsigned int filament_id) const
{
    if (! this->uses_multiple_nozzle_diameters() || filament_id == 0)
        return this->skirt_flow();
    ConfigOptionFloatOrPercent width = m_config.initial_layer_line_width;
    if (width.value <= 0)
        width = m_objects.empty() ? m_config.initial_layer_line_width : m_objects.front()->config().line_width;
    return Flow::new_from_config_width(frPerimeter, Flow::width_for_nozzle(width, m_full_print_config),
        float(nozzle_diameter_for_filament(m_config, int(filament_id), this->filament_map_assigns_tools())), float(this->skirt_first_layer_height()));
}

Flow Print::skirt_flow() const
{

    // Orca: fall back to m_config if no objects are present
    ConfigOptionFloatOrPercent width = m_config.initial_layer_line_width;
    if (width.value <= 0)
        width = m_objects.empty() ? m_config.initial_layer_line_width : m_objects.front()->config().line_width;

    /* We currently use a random object's support material extruder.
       While this works for most cases, we should probably consider all of the support material
       extruders and take the one with, say, the smallest index;
       The same logic should be applied to the code that selects the extruder during G-code
       generation as well. */
    if (multi_nozzle_diameter_mode_enabled(m_full_print_config)) {
        // The shared skirt loops have to fit the widest bead any filament of the plate lays.
        const std::vector<unsigned int> filaments = this->extruders();
        if (! filaments.empty()) {
            Flow flow = this->skirt_flow(filaments.front() + 1);
            for (unsigned int filament : filaments)
                if (Flow candidate = this->skirt_flow(filament + 1); candidate.spacing() > flow.spacing())
                    flow = candidate;
            return flow;
        }
    }
    return Flow::new_from_config_width(
        frPerimeter,
        // Flow::new_from_config_width takes care of the percent to value substitution
        width,
        // ORCA: resolve the actual nozzle the support filament is printed with (dual-nozzle printers).
        (float)nozzle_diameter_for_filament(m_config, m_objects.empty() ? 0 : m_objects.front()->config().support_filament, this->filament_map_assigns_tools()),
        (float)this->skirt_first_layer_height());
}

bool Print::has_support_material() const
{
    for (const PrintObject *object : m_objects)
        if (object->has_support_material())
            return true;
    return false;
}

bool Print::has_spiral_mode() const
{
    if (m_config.spiral_mode)
        return true;
    for (const PrintObject *object : m_objects) {
        const PrintObjectRegions *shared_regions = object->shared_regions();
        if (shared_regions == nullptr)
            continue;
        for (const PrintObjectRegions::LayerRangeRegions &layer_range : shared_regions->layer_ranges)
            if (dynamic_config_range_spiral_mode(layer_range.config))
                return true;
    }
    return false;
}

/*  This method assigns extruders to the volumes having a material
    but not having extruders set in the volume config. */
void Print::auto_assign_extruders(ModelObject* model_object) const
{
    // only assign extruders if object has more than one volume
    if (model_object->volumes.size() < 2)
        return;

//    size_t extruders = m_config.nozzle_diameter.values.size();
    for (size_t volume_id = 0; volume_id < model_object->volumes.size(); ++ volume_id) {
        ModelVolume *volume = model_object->volumes[volume_id];
        //FIXME Vojtech: This assigns an extruder ID even to a modifier volume, if it has a material assigned.
        if ((volume->is_model_part() || volume->is_modifier()) && ! volume->material_id().empty() && ! volume->config.has("extruder"))
            volume->config.set("extruder", int(volume_id + 1));
    }
}

void  PrintObject::set_shared_object(PrintObject *object)
{
    m_shared_object = object;
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": this=%1%, found shared object from %2%")%this%m_shared_object;
}

void  PrintObject::clear_shared_object()
{
    if (m_shared_object) {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": this=%1%, clear previous shared object data %2%")%this %m_shared_object;
        m_layers.clear();
        m_support_layers.clear();

        m_shared_object = nullptr;

        invalidate_all_steps_without_cancel();
    }
}

void  PrintObject::copy_layers_from_shared_object()
{
    if (m_shared_object) {
        // Orca: Print::process() calls this once per slice for each sharing object, after clear_shared_object() has
        // emptied any earlier alias, so the vectors hold only layers this object sliced itself before it started sharing
        // (or nothing). Free them here, as clear_support_layers() / clear_layers() would; those skip deletion while
        // m_shared_object is set. The belt-only data they also free is always empty here, because belt printers never
        // share layers.
        for (SupportLayer *layer : m_support_layers)
            delete layer;
        for (Layer *layer : m_layers)
            delete layer;
        m_layers.clear();
        m_support_layers.clear();

        firstLayerObjSliceByVolume.clear();
        firstLayerObjSliceByGroups.clear();

        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": this=%1%, copied layers from object %2%")%this%m_shared_object;
        m_layers = m_shared_object->layers();
        m_support_layers = m_shared_object->support_layers();

        firstLayerObjSliceByVolume = m_shared_object->firstLayerObjSlice();
        firstLayerObjSliceByGroups = m_shared_object->firstLayerObjGroups();
    }
}

void  PrintObject::copy_layers_overhang_from_shared_object()
{
    if (m_shared_object) {
        for (size_t index = 0; index <  m_layers.size() && index <  m_shared_object->m_layers.size(); index++)
        {
            Layer* layer_src = m_layers[index];
            layer_src->loverhangs = m_shared_object->m_layers[index]->loverhangs;
            layer_src->loverhangs_bbox = m_shared_object->m_layers[index]->loverhangs_bbox;
        }
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": this=%1%, copied layer overhang from object %2%")%this%m_shared_object;
    }
}


// BBS
BoundingBox PrintObject::get_first_layer_bbox(float& a, float& layer_height, std::string& name)
{
    BoundingBox bbox;
    a = 0;
    name = this->model_object()->name;
    if (layer_count() > 0) {
        auto layer = get_layer(0);
        layer_height = layer->height;
        // Instances share the same slices, but have different positions on the plate.
        BoundingBox layer_bbox;
        for (const auto &bb : layer->lslices_bboxes)
            layer_bbox.merge(bb);
        if (layer_bbox.defined) {
            for (const auto &instance : instances()) {
                BoundingBox bb = layer_bbox;
                bb.translate(instance.shift_without_plate_offset());
                bbox.merge(bb);
            }
        }
        for (auto slice : layer->lslices) {
            a += area(slice);
        }
    }
    // Guard on `defined`: make_brim() can return before assigning this (it does on
    // belt printers, where has_brim() is still true but the plate brim is skipped),
    // and overwriting a valid bbox with an undefined one corrupted the first-layer
    // centre and the GUI's first-layer area readout.
    if (has_brim() && firstLayerObjectBrimBoundingBox.defined)
        bbox = firstLayerObjectBrimBoundingBox;
    // Belt brim: the apron reaches ahead of the object along the belt.
    if (has_belt_brim()) {
        const Point shift = instances().empty() ? Point(0, 0) : instances()[0].shift_without_plate_offset();
        for (const ExPolygons &areas : m_belt_brim_areas_by_layer)
            for (const ExPolygon &ex : areas) {
                BoundingBox bb = get_extents(ex.contour);
                bb.translate(shift.x(), shift.y());
                bbox.merge(bb);
            }
        for (const BeltBrimBand &band : m_belt_brim_prologue)
            for (const ExPolygon &ex : band.areas) {
                BoundingBox bb = get_extents(ex.contour);
                bb.translate(shift.x(), shift.y());
                bbox.merge(bb);
            }
    }
    return bbox;
}

// BBS: map print object with its first layer's first extruder
std::map<ObjectID, unsigned int> getObjectExtruderMap(const Print& print) {
    std::map<ObjectID, unsigned int> objectExtruderMap;
    for (const PrintObject* object : print.objects()) {
        if (object->config().brim_filament_id.value > 0) {
            objectExtruderMap.insert(std::make_pair(object->id(), (unsigned int)object->config().brim_filament_id.value));
        }
        else if (print.uses_multiple_nozzle_diameters() && object->object_brim_filament > 0) {
            // A coarse wall filament with the smallest id may print its bed band only above the first layer.
            objectExtruderMap.insert(std::make_pair(object->id(), (unsigned int)object->object_brim_filament));
        }
        // BBS
        else if (object->object_first_layer_wall_extruders.empty()){
            unsigned int objectFirstLayerFirstExtruder = print.config().filament_diameter.size();
            auto firstLayerRegions = object->layers().front()->regions();
            if (!firstLayerRegions.empty()) {
                for (const LayerRegion* regionPtr : firstLayerRegions) {
                    if (regionPtr->has_extrusions())
                        objectFirstLayerFirstExtruder = std::min(objectFirstLayerFirstExtruder,
                          regionPtr->region().extruder(frExternalPerimeter));
                }
            }
            objectExtruderMap.insert(std::make_pair(object->id(), objectFirstLayerFirstExtruder));
        }
        else if (print.uses_multiple_nozzle_diameters() && object->object_brim_filament > 0) {
            // A coarse wall filament with the smallest id may print its bed band only above the first layer.
            objectExtruderMap.insert(std::make_pair(object->id(), (unsigned int)object->object_brim_filament));
        }
        else {
            objectExtruderMap.insert(std::make_pair(object->id(), object->object_first_layer_wall_extruders.front()));
        }
    }
    return objectExtruderMap;
}

// Slicing process, running at a background thread.
void Print::process(long long *time_cost_with_cache, bool use_cache)
{
    if (multi_nozzle_diameter_mode_enabled(m_full_print_config))
        if (const StringObjectException error = this->validate(); !error.string.empty())
            throw SlicingError(error.string);

    long long start_time = 0, end_time = 0;
    if (time_cost_with_cache)
        *time_cost_with_cache = 0;

    {
        const auto* sp = this->config().option<ConfigOptionStrings>("slicing_pipeline_plugin");
        m_pipeline_plugin_active = s_slicing_pipeline_hook_fn && sp && !sp->values.empty();
    }

    name_tbb_thread_pool_threads_set_locale();

    // IMEX firmware-managed zones: settle the emission-frame shift from the applied config
    // before anything runs. Zero for every printer that is not IMEX + firmware-managed.
    this->update_imex_slice_offset();

    //compute the PrintObject with the same geometries
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": this=%1%, enter, use_cache=%2%, object size=%3%")%this%use_cache%m_objects.size();
    if (m_objects.empty())
        return;
    m_map_assigns_tools_sliced = this->filament_map_assigns_tools();

    // Belt purge prism: _plan_belt_purge() (psWipeTower) truncates the prism's
    // layers and drops its unclaimed fills, stashing both so a replan can undo
    // them. The object steps below regenerate per-layer content over m_layers
    // ONLY, so if any of them is about to rerun the stashes must go back first;
    // otherwise truncated layers keep stale perimeters/fills and dropped fills
    // are re-inserted next to freshly generated ones. Every object-step
    // invalidation also invalidates psWipeTower, so "psWipeTower not done" is
    // exactly "some object step may rerun" -- and when it IS done nothing below
    // regenerates, and the plan's edits have to stay.
    if (!this->is_step_done(psWipeTower))
        for (PrintObject *obj : m_objects)
            obj->belt_undo_purge_plan();

    {
        LifecycleEventContext ctx;
        ctx.id = std::to_string(m_model.id().id);
        ctx.name = get_model_name();
        ctx.code = LifecycleEvtCode::Ok;
        ctx.cancellation_check = [this]() { return canceled(); };
        fire_lifecycle_event(LifecycleEvent::SliceStarted, ctx);
    }

    for (PrintObject *obj : m_objects)
        obj->clear_shared_object();

    //add the print_object share check logic
    auto is_print_object_the_same = [](const PrintObject* object1, const PrintObject* object2) -> bool{
        if (object1->trafo().matrix() != object2->trafo().matrix())
            return false;
        // Layers are stored relative to center_offset(), which comes from the first instance of each ModelObject, so it
        // can differ between objects with the same trafo. Sharing the layers would then print the object in the wrong place.
        if (object1->center_offset() != object2->center_offset())
            return false;
        const ModelObject* model_obj1 = object1->model_object();
        const ModelObject* model_obj2 = object2->model_object();
        if (model_obj1->volumes.size() != model_obj2->volumes.size())
            return false;
        bool has_extruder1 = model_obj1->config.has("extruder");
        bool has_extruder2 = model_obj2->config.has("extruder");
        if ((has_extruder1 != has_extruder2)
            || (has_extruder1 && model_obj1->config.extruder() != model_obj2->config.extruder()))
            return false;
        for (int index = 0; index < model_obj1->volumes.size(); index++) {
            const ModelVolume &model_volume1 = *model_obj1->volumes[index];
            const ModelVolume &model_volume2 = *model_obj2->volumes[index];
            if (model_volume1.type() != model_volume2.type())
                return false;
            if (model_volume1.mesh_ptr() != model_volume2.mesh_ptr())
                return false;
            if (!(model_volume1.get_transformation() == model_volume2.get_transformation()))
                return false;
            has_extruder1 = model_volume1.config.has("extruder");
            has_extruder2 = model_volume2.config.has("extruder");
            if ((has_extruder1 != has_extruder2)
                || (has_extruder1 && model_volume1.config.extruder() != model_volume2.config.extruder()))
                return false;
            if (!model_volume1.supported_facets.equals(model_volume2.supported_facets))
                return false;
            if (!model_volume1.seam_facets.equals(model_volume2.seam_facets))
                return false;
            if (!model_volume1.mmu_segmentation_facets.equals(model_volume2.mmu_segmentation_facets))
                return false;
            if (!model_volume1.fuzzy_skin_facets.equals(model_volume2.fuzzy_skin_facets))
                return false;
            if (!model_volume1.painted_modifier_facets.equals(model_volume2.painted_modifier_facets) ||
                model_volume1.painted_modifier_depth != model_volume2.painted_modifier_depth)
                return false;
            if (model_volume1.config.get() != model_volume2.config.get())
                return false;
        }
        //if (!object1->config().equals(object2->config()))
        //    return false;
        if (model_obj1->layer_height_profile.get() != model_obj2->layer_height_profile.get())
            return false;
        if (model_obj1->config.get() != model_obj2->config.get())
            return false;
        // Height range modifiers give the layers in their range other regions, so an object whose ranges differ
        // cannot take over the other object's layers.
        const t_layer_config_ranges &ranges1 = model_obj1->layer_config_ranges;
        const t_layer_config_ranges &ranges2 = model_obj2->layer_config_ranges;
        if (ranges1.size() != ranges2.size()
            || !std::equal(ranges1.begin(), ranges1.end(), ranges2.begin(), [](const auto &range1, const auto &range2) {
                   return range1.first == range2.first && range1.second.get() == range2.second.get();
               }))
            return false;
        return true;
    };
    int object_count = m_objects.size();
    std::set<PrintObject*> need_slicing_objects;
    std::set<PrintObject*> re_slicing_objects;
    // Belt global modes couple each object's bed position into its layer Z values,
    // so sharing layers between "identical" objects is wrong.
    bool belt_no_share = m_config.belt_printer.value;
    if (!use_cache) {
        for (int index = 0; index < object_count; index++)
        {
            PrintObject *obj =  m_objects[index];
            if (!belt_no_share) {
                for (PrintObject *slicing_obj : need_slicing_objects)
                {
                    if (is_print_object_the_same(obj, slicing_obj)) {
                        obj->set_shared_object(slicing_obj);
                        break;
                    }
                }
            }
            if (!obj->get_shared_object())
                need_slicing_objects.insert(obj);
        }
    }
    else {
        for (int index = 0; index < object_count; index++)
        {
            PrintObject *obj =  m_objects[index];
            if (obj->layer_count() > 0)
                need_slicing_objects.insert(obj);
        }
        for (int index = 0; index < object_count; index++)
        {
            PrintObject *obj =  m_objects[index];
            bool found_shared = false;
            if (need_slicing_objects.find(obj) == need_slicing_objects.end()) {
                if (!belt_no_share) {
                    for (PrintObject *slicing_obj : need_slicing_objects)
                    {
                        if (is_print_object_the_same(obj, slicing_obj)) {
                            obj->set_shared_object(slicing_obj);
                            found_shared = true;
                            break;
                        }
                    }
                }
                if (!found_shared) {
                    BOOST_LOG_TRIVIAL(warning) << boost::format("Also can not find the shared object, identify_id %1%, maybe shared object is skipped")%obj->model_object()->instances[0]->loaded_id;
                    //throw Slic3r::SlicingError("Cannot find the cached data.");
                    //don't report errot, set use_cache to false, and reslice these objects
                    need_slicing_objects.insert(obj);
                    re_slicing_objects.insert(obj);
                    //use_cache = false;
                }
            }
        }
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": total object counts %1% in current print, need to slice %2%")%m_objects.size()%need_slicing_objects.size();
    BOOST_LOG_TRIVIAL(info) << "Starting the slicing process." << log_memory_info();
    // Runs a step on the objects `needs` selects and `skip` on the others. A step of an object reads that object and
    // the print's configuration only, which the support step has always relied on, so the objects run the step
    // together: one after another, each object's serial parts and slowest layers kept most of the cores idle.
    // A slicing pipeline plugin runs its hook between the objects, so with one active they keep their order.
    // Nothing enforces that rule. In particular, the PrintObjects made from one ModelObject, one per distinct instance
    // transformation, share its ModelVolumes, whose lazily filled caches are not guarded: a step must not fill them
    // (ModelVolume::is_splittable() is the exception, under a lock).
    auto for_each_object_step = [this](auto &&needs, auto &&process, auto &&skip) {
        std::vector<PrintObject*> objects;
        for (PrintObject *obj : m_objects)
            if (! needs(obj))
                skip(obj);
            else if (m_pipeline_plugin_active)
                process(obj);
            else
                objects.push_back(obj);
        if (objects.size() == 1)
            process(objects.front());
        else if (objects.size() > 1)
            parallel_for_first_error(objects.size(), 1, [&process, &objects](size_t i) { process(objects[i]); });
    };
    if (!use_cache) {
        // Fire the SlicingPipeline hook for `obj` iff it just (re)computed `pstep` this pass.
        auto hook_after = [this](PrintObject* obj, bool was_done, PrintObjectStep pstep, SlicingPipelineStepPlugin sstep) {
            if (m_pipeline_plugin_active && !was_done && obj->is_step_done(pstep))
                run_pipeline_hook(sstep, obj);
        };
        auto needs_slicing = [&need_slicing_objects](PrintObject *obj) { return need_slicing_objects.count(obj) != 0; };

        // SlicingPipeline: dedicated slice loop so the Slice boundary is hookable before perimeters.
        for_each_object_step(needs_slicing, [&](PrintObject *obj) {
                const bool was_done = obj->is_step_done(posSlice);
                obj->slice();
                hook_after(obj, was_done, posSlice, SlicingPipelineStepPlugin::posSlice);
                // re-snapshot each layer's raw_slices AFTER the Slice hook ran, so the
                // plugin's mutation becomes the untyped baseline. Without this, a later
                // perimeter-only re-run (make_perimeters -> restore_untyped_slices) reverts
                // slices to the PRE-hook geometry while posSlice stays cached (the hook does
                // not re-fire), silently un-applying the mutation; raw_slices consumers
                // (sharp-tail support, ToolOrdering) also read this backup directly. Gated on
                // an active plugin AND a genuine (re)slice, so the inactive path is untouched
                // and re-backing-up an unmutated layer is a harmless identical copy.
                if (m_pipeline_plugin_active && !was_done && obj->is_step_done(posSlice))
                    for (Layer *layer : obj->layers())
                        layer->backup_untyped_slices();
            }, [](PrintObject *obj) {
                if (obj->set_started(posSlice)) obj->set_done(posSlice);   // shared/duplicate — no hook
            });
        for_each_object_step(needs_slicing, [&](PrintObject *obj) {
                const bool was_done = obj->is_step_done(posPerimeters);
                obj->make_perimeters();   // slice() inside is a no-op: posSlice already DONE
                hook_after(obj, was_done, posPerimeters, SlicingPipelineStepPlugin::posPerimeters);
            }, [](PrintObject *obj) {
                if (obj->set_started(posPerimeters)) obj->set_done(posPerimeters);
            });
        for_each_object_step(needs_slicing, [&](PrintObject *obj) {
                const bool was_done = obj->is_step_done(posEstimateCurledExtrusions);
                obj->estimate_curled_extrusions();
                hook_after(obj, was_done, posEstimateCurledExtrusions, SlicingPipelineStepPlugin::posEstimateCurledExtrusions);
            }, [](PrintObject *obj) {
                if (obj->set_started(posEstimateCurledExtrusions))
                    obj->set_done(posEstimateCurledExtrusions);
            });
        for_each_object_step(needs_slicing, [&](PrintObject *obj) {
                // split prepare_infill (fill-surface prep) from infill (make_fills) so a
                // plugin can mutate fill surfaces at the PrepareInfill seam and have make_fills
                // consume them (unlike the Infill seam, which fires after the fills are already
                // built). infill() re-invokes prepare_infill() as a no-op once posPrepareInfill
                // is DONE, so this is a mechanical split mirroring the slice/perimeters loop.
                const bool prepare_was_done = obj->is_step_done(posPrepareInfill);
                obj->prepare_infill();
                hook_after(obj, prepare_was_done, posPrepareInfill, SlicingPipelineStepPlugin::posPrepareInfill);
                const bool was_done = obj->is_step_done(posInfill);
                obj->infill();
                hook_after(obj, was_done, posInfill, SlicingPipelineStepPlugin::posInfill);
            }, [](PrintObject *obj) {
                if (obj->set_started(posPrepareInfill))
                    obj->set_done(posPrepareInfill);
                if (obj->set_started(posInfill))
                    obj->set_done(posInfill);
            });
        for_each_object_step(needs_slicing, [&](PrintObject *obj) {
                const bool was_done = obj->is_step_done(posIroning);
                obj->ironing();
                hook_after(obj, was_done, posIroning, SlicingPipelineStepPlugin::posIroning);
            }, [](PrintObject *obj) {
                if (obj->set_started(posIroning))
                    obj->set_done(posIroning);
            });

        // Z-Contouring
        for (PrintObject *obj : m_objects) {
            bool need_contouring = need_slicing_objects.count(obj) != 0 && obj->need_z_contouring();
            if (need_contouring) {
                const bool was_done = obj->is_step_done(posContouring);
                obj->contour_z();
                hook_after(obj, was_done, posContouring, SlicingPipelineStepPlugin::posContouring);
            } else {
                if (obj->set_started(posContouring))
                    obj->set_done(posContouring);
            }
        }

        // SlicingPipeline: support runs in the parallel block below; the hook must fire in a
        // sequential loop afterward. Snapshot per-object done-state just before the parallel_for.
        std::vector<char> sup_was_done(m_objects.size(), 1);
        if (m_pipeline_plugin_active)
            for (size_t i = 0; i < m_objects.size(); ++i)
                sup_was_done[i] = m_objects[i]->is_step_done(posSupportMaterial) ? 1 : 0;

        tbb::parallel_for(tbb::blocked_range<int>(0, int(m_objects.size())),
            [this, need_slicing_objects](const tbb::blocked_range<int>& range) {
                for (int i = range.begin(); i < range.end(); i++) {
                    PrintObject* obj = m_objects[i];
                    if (need_slicing_objects.count(obj) != 0) {
                        // The belt brim follows sequentially below.
                        obj->generate_support_material(false);
                    }
                    else {
                        if (obj->set_started(posSupportMaterial))
                            obj->set_done(posSupportMaterial);
                    }
                }
            }
        );
        // The belt brim keeps clear of every object's layers and support layers,
        // so it runs once no support step is rebuilding them any more.
        for (PrintObject *obj : m_objects)
            obj->generate_belt_brim();

        if (m_pipeline_plugin_active)
            for (size_t i = 0; i < m_objects.size(); ++i)
                if (need_slicing_objects.count(m_objects[i]) != 0 && !sup_was_done[i]
                    && m_objects[i]->is_step_done(posSupportMaterial))
                    run_pipeline_hook(SlicingPipelineStepPlugin::posSupportMaterial, m_objects[i]);

        for_each_object_step(needs_slicing, [&](PrintObject *obj) {
                const bool was_done = obj->is_step_done(posDetectOverhangsForLift);
                obj->detect_overhangs_for_lift();
                hook_after(obj, was_done, posDetectOverhangsForLift, SlicingPipelineStepPlugin::posDetectOverhangsForLift);
            }, [](PrintObject *obj) {
                if (obj->set_started(posDetectOverhangsForLift))
                    obj->set_done(posDetectOverhangsForLift);
            });
    }
    else {
        for (PrintObject *obj : m_objects) {
            if (re_slicing_objects.count(obj) == 0) {
                if (obj->set_started(posSlice))
                    obj->set_done(posSlice);
                if (obj->set_started(posPerimeters))
                    obj->set_done(posPerimeters);
                if (obj->set_started(posPrepareInfill))
                    obj->set_done(posPrepareInfill);
                if (obj->set_started(posInfill))
                    obj->set_done(posInfill);
                if (obj->set_started(posIroning))
                    obj->set_done(posIroning);
                if (obj->set_started(posContouring))
                    obj->set_done(posContouring);
                if (obj->set_started(posSupportMaterial))
                    obj->set_done(posSupportMaterial);
                if (obj->set_started(posDetectOverhangsForLift))
                    obj->set_done(posDetectOverhangsForLift);
            }
            else {
                obj->make_perimeters();
                obj->infill();
                obj->ironing();
                obj->generate_support_material();
                obj->detect_overhangs_for_lift();
                obj->estimate_curled_extrusions();
            }
        }
    }

    for (PrintObject *obj : m_objects)
    {
        if (need_slicing_objects.count(obj) == 0) {
            obj->copy_layers_from_shared_object();
            obj->copy_layers_overhang_from_shared_object();
        }
    }



    if (this->set_started(psWipeTower)) {
        {
            std::vector<std::set<int>> geometric_unprintables(m_config.nozzle_diameter.size());
            for (PrintObject* obj : m_objects) {
                std::vector<std::set<int>> obj_geometric_unprintables = obj->detect_extruder_geometric_unprintables();
                for (size_t idx = 0; idx < obj_geometric_unprintables.size(); ++idx) {
                    if (idx < geometric_unprintables.size()) {
                        geometric_unprintables[idx].insert(obj_geometric_unprintables[idx].begin(), obj_geometric_unprintables[idx].end());
                    }
                }
            }
            this->set_geometric_unprintable_filaments(geometric_unprintables);
        }

        m_wipe_tower_data.clear();
        m_tool_ordering.clear();
        m_lane_layout_advice.reset();
        // Orca: _make_wipe_tower() sets it up only for a tower it generates, so none is left from an earlier
        // slicing of the plate, nor uninitialized when the plate turns out to change no filament.
        m_fake_wipe_tower = FakeWipeTower();
        if (this->has_belt_purge_tower() && this->config().print_sequence != PrintSequence::ByObject) {
            this->_plan_belt_purge();
        }
        else if (this->has_wipe_tower()) {
            this->_make_wipe_tower();
        }
        else if (this->config().print_sequence != PrintSequence::ByObject) {
            // Initialize the tool ordering, so it could be used by the G-code preview slider for planning tool changes and filament switches.
            m_tool_ordering = ToolOrdering(*this, -1, false);
            m_tool_ordering.sort_and_build_data(*this, -1, false);
            if (m_tool_ordering.empty() || m_tool_ordering.last_extruder() == unsigned(-1))
                throw Slic3r::SlicingError(L("The print is empty. The model is not printable with current print settings."));

        }
        m_lane_layout_advice = Slic3r::lane_layout_advice(*this);
        this->set_done(psWipeTower);
        if (m_pipeline_plugin_active) run_pipeline_hook(SlicingPipelineStepPlugin::psWipeTower, nullptr);
    }

    if (this->has_wipe_tower()) {
        m_fake_wipe_tower.set_pos({ m_config.wipe_tower_x.get_at(m_plate_index), m_config.wipe_tower_y.get_at(m_plate_index) });
        // Validated on every process() run rather than only when the wipe tower step is (re)generated.
        // Moving the tower changes only wipe_tower_x/y, which invalidates psSkirtBrim but not psWipeTower,
        // so a validate call living inside _make_wipe_tower would be skipped and keep using the stale
        // position, missing a fresh collision. The tower geometry (tool_changes) is stored in the local
        // frame and is position independent, so re-checking here with the current position is correct.
        this->validate_compacted_wipe_tower_clearance();
    }

    if (this->set_started(psSkirtBrim)) {
        this->set_status(70, L("Generating skirt & brim"));

        if (time_cost_with_cache)
            start_time = (long long)Slic3r::Utils::get_current_time_utc();

        m_skirt.clear();
        m_skirt_brim_groups.clear();
        m_has_shared_per_object_skirt = false;
        m_skirt_convex_hull.clear();
        m_objectBrimAreasByInstance.clear();
        m_first_layer_convex_hull.points.clear();
        for (PrintObject *object : m_objects)  object->m_skirt.clear();

        //BBS: get the objects' indices when GCodes are generated
        ToolOrdering tool_ordering;
        unsigned int initial_extruder_id = (unsigned int)-1;
        bool         has_wipe_tower = false;
        std::vector<const PrintInstance*> 					print_object_instances_ordering;
        std::vector<const PrintInstance*>::const_iterator 	print_object_instance_sequential_active;
        std::vector<std::pair<coordf_t, std::vector<GCode::LayerToPrint>>> layers_to_print = GCode::collect_layers_to_print(*this);
        std::vector<unsigned int> printExtruders;
        // Per-object first-layer mixed-slot resolutions for the by-object remap below
        // (BBS reads them from m_sequential_print_data->object_tool_ordering_map).
        std::map<ObjectID, std::map<unsigned int, unsigned int>> seq_mixed_resolution;
        // Cleared on every process so a print-sequence or selector-mode change can never leave
        // stale object pointers behind; repopulated below only by the sequential selector path.
        m_sequential_dynamic_orderings.clear();
        if (this->config().print_sequence == PrintSequence::ByObject) {
            // Order object instances for sequential print.
            print_object_instances_ordering = sort_object_instances_by_model_order(*this);
            // A mixed slot is virtual; only its components reach a nozzle. These per-object orderings
            // are unsorted (no resolve_mixed_filaments), so expand the slots here for the grouping, the
            // unprintable sets and the slice-used lists. Because the expansion happens here rather than
            // on the sorted orderings, the first-layer used set lists every component of a mixed slot,
            // not just the one layer 0 resolves to. No-op without mixed filaments.
            const auto &is_mixed  = m_config.filament_is_mixed.values;
            const auto &comp_strs = m_config.filament_mixed_components.values;
            const bool  has_mixed = has_any_mixed_filament(is_mixed);
            std::vector<unsigned int> first_layer_used_filaments;
            std::vector<std::vector<unsigned int>> all_filaments;
            for (print_object_instance_sequential_active = print_object_instances_ordering.begin(); print_object_instance_sequential_active != print_object_instances_ordering.end(); ++print_object_instance_sequential_active) {
                tool_ordering = ToolOrdering(*(*print_object_instance_sequential_active)->print_object, initial_extruder_id);
                for (size_t idx = 0; idx < tool_ordering.layer_tools().size(); ++idx) {
                    auto layer_filament = tool_ordering.layer_tools()[idx].extruders;
                    if (has_mixed)
                        layer_filament = expand_mixed_filaments(layer_filament, is_mixed, comp_strs);
                    all_filaments.emplace_back(layer_filament);
                    if (idx == 0)
                        first_layer_used_filaments.insert(first_layer_used_filaments.end(), layer_filament.begin(), layer_filament.end());
                }
            }
            sort_remove_duplicates(first_layer_used_filaments);
            auto used_filaments = collect_sorted_used_filaments(all_filaments);
            this->set_slice_used_filaments(first_layer_used_filaments,used_filaments);

            auto physical_unprintables = this->get_physical_unprintable_filaments(used_filaments);
            auto geometric_unprintables = this->get_geometric_unprintable_filaments();
            if (has_mixed)
                expand_mixed_slots_in_unprintables(geometric_unprintables, is_mixed, comp_strs);
            auto filament_unprintable_volumes = this->get_filament_unprintable_flow(used_filaments);
            // Selector (per-layer regroup) prints skip the static grouping: their print-wide result
            // is stitched from the per-object plans after the ordering loop below.
            const bool dynamic_reorder = this->is_dynamic_group_reorder();
            if (!dynamic_reorder) {
                std::vector<int>filament_maps = this->get_filament_maps();
                auto map_mode = get_filament_map_mode();
                // Grouping returns a nozzle-aware result; the 1-based extruder map for the by-object
                // path is derived from it. It is computed in every static map mode (in manual modes it
                // mirrors the user's assignment) and published print-wide: GCode's per-nozzle
                // placeholder and config-index lookups read it via get_layered_nozzle_group_result(),
                // and without it sequential exports on multi-nozzle printers see an empty nozzle table
                // (e.g. nozzle_diameter_at_nozzle_id[]) and custom g-code fails to resolve.
                auto grouping_result = ToolOrdering::get_recommended_filament_maps(all_filaments, this, map_mode, physical_unprintables, geometric_unprintables, filament_unprintable_volumes);
                this->set_nozzle_group_result(std::make_shared<MultiNozzleUtils::LayeredNozzleGroupResult>(grouping_result));
                // Orca: the sequential write-back stays gated to auto modes. In manual modes the
                // config maps already carry the user's assignment (the per-object ToolOrdering below
                // consumes them directly), so a write-back would only re-store the pre-slice values;
                // keeping the gate avoids churning the config on every sequential manual slice.
                if (map_mode < FilamentMapMode::fmmManual) {
                    auto derived_maps = grouping_result.get_extruder_map(false);
                    if (!derived_maps.empty()) {
                        filament_maps = derived_maps;
                        // Write the maps back: used filaments adopt the engine's extruder/nozzle
                        // choice, unused ones keep their config assignment.
                        // Orca: the config maps are the merge base; fall back to a synthesized base
                        // when no producer sized them to the filament count (CLI runs until the
                        // per-filament synthesis lands there), where indexing per filament would
                        // run out of bounds.
                        std::vector<int> base_filament_map = m_config.filament_map.values;
                        if (base_filament_map.size() != derived_maps.size())
                            base_filament_map.assign(derived_maps.size(), 1);
                        std::vector<int> base_volume_map = m_config.filament_volume_map.values;
                        if (base_volume_map.size() != derived_maps.size())
                            base_volume_map.assign(derived_maps.size(), (int)nvtStandard);
                        update_filament_maps_to_config(FilamentGroupUtils::update_used_filament_values(base_filament_map, derived_maps, used_filaments),
                                                       FilamentGroupUtils::update_used_filament_values(base_volume_map, grouping_result.get_volume_map(), used_filaments),
                                                       grouping_result.get_nozzle_map());
                    }
                }
                // check map valid both in auto and mannual mode
                std::transform(filament_maps.begin(), filament_maps.end(), filament_maps.begin(), [](int value) {return value - 1; });
            }

            //        print_object_instances_ordering = sort_object_instances_by_max_z(print);
            const PrintObject                     *prev_planned_object = nullptr;
            unsigned int                           seq_last_extruder   = (unsigned int)-1;
            MultiNozzleUtils::NozzleStatusRecorder nozzle_status;
            std::vector<std::vector<int>>          nozzle_map_per_layer;
            std::vector<std::vector<unsigned int>> stitched_layer_filaments;
            print_object_instance_sequential_active = print_object_instances_ordering.begin();
            std::vector<unsigned int> used_mixed_filaments;
            for (; print_object_instance_sequential_active != print_object_instances_ordering.end(); ++print_object_instance_sequential_active) {
                const PrintObject *print_object = (*print_object_instance_sequential_active)->print_object;
                if (dynamic_reorder) {
                    if (print_object != prev_planned_object) {
                        // Plan each unique object once, threading the physical nozzle occupancy and
                        // the previous object's last filament into the next plan; repeated instances
                        // of an object reuse the plan, mirroring the export loop's reuse.
                        ToolOrdering ordering(*print_object, seq_last_extruder);
                        ordering.set_nozzle_status(nozzle_status);
                        ordering.sort_and_build_data(*print_object, seq_last_extruder);
                        nozzle_status = ordering.get_nozzle_status();
                        if (ordering.last_extruder() != static_cast<unsigned int>(-1))
                            seq_last_extruder = ordering.last_extruder();
                        const auto &object_maps = ordering.get_layered_nozzle_group_result().get_layer_filament_nozzle_maps();
                        nozzle_map_per_layer.insert(nozzle_map_per_layer.end(), object_maps.begin(), object_maps.end());
                        // Orca: the stitch input comes from the same orderings that produced the
                        // per-layer maps — the collection loop above is per-instance and seeded -1,
                        // so its layers are misaligned with these plans. layer_tools() of a sorted
                        // ordering already carries the planned per-layer filament order.
                        for (const auto &layer_tool : ordering.layer_tools())
                            stitched_layer_filaments.emplace_back(layer_tool.extruders);
                        m_sequential_dynamic_orderings[print_object] = std::move(ordering);
                        prev_planned_object = print_object;
                    }
                    tool_ordering = m_sequential_dynamic_orderings.at(print_object);
                } else {
                    tool_ordering = ToolOrdering(*print_object, initial_extruder_id);
                    tool_ordering.sort_and_build_data(*print_object, initial_extruder_id);
                    if (!tool_ordering.layer_tools().empty())
                        seq_mixed_resolution[print_object->id()] = tool_ordering.layer_tools().front().mixed_filament_resolution;
                }
                // Only sorted orderings have run resolve_mixed_filaments, so only they know which
                // mixed slots actually print.
                append(used_mixed_filaments, tool_ordering.used_mixed_filaments());
                if ((initial_extruder_id = tool_ordering.first_extruder()) != static_cast<unsigned int>(-1)) {
                    append(printExtruders, tool_ordering.tools_for_layer(layers_to_print.front().first).extruders);
                }
            }
            sort_remove_duplicates(used_mixed_filaments);
            this->set_slice_used_mixed_filaments(used_mixed_filaments);
            if (dynamic_reorder && m_objects.size() > 1) {
                // Stitch the per-object plans into one print-wide selector result. A single-object
                // sequential print publishes (and writes back) from its own ordering instead: the
                // per-object publish gate treats one object as not sequential.
                auto stitched = ToolOrdering::build_sequential_group_result(this, std::move(nozzle_map_per_layer), stitched_layer_filaments,
                                                                            stitched_layer_filaments, used_filaments, physical_unprintables,
                                                                            geometric_unprintables, filament_unprintable_volumes);
                this->set_nozzle_group_result(std::make_shared<MultiNozzleUtils::LayeredNozzleGroupResult>(stitched));
                update_to_config_by_nozzle_group_result(stitched);
            }
        }
        else {
            tool_ordering = this->tool_ordering();
            tool_ordering.assign_custom_gcodes(*this);

            std::vector<unsigned int> first_layer_used_filaments;
            if (!tool_ordering.layer_tools().empty())
                first_layer_used_filaments = tool_ordering.layer_tools().front().extruders;

            this->set_slice_used_filaments(first_layer_used_filaments, tool_ordering.all_extruders());
            this->set_slice_used_mixed_filaments(tool_ordering.used_mixed_filaments());
            has_wipe_tower = this->has_wipe_tower() && tool_ordering.has_wipe_tower();
            initial_extruder_id = tool_ordering.first_extruder();
            print_object_instances_ordering = chain_print_object_instances(*this);
            append(printExtruders, tool_ordering.tools_for_layer(layers_to_print.front().first).extruders);
        }

        auto objectExtruderMap = getObjectExtruderMap(*this);
        // Resolve mixed filament virtual slots to physical components so brim
        // extruder matching works correctly (mixed slot IDs are not present
        // in printExtruders after ToolOrdering::resolve_mixed_filaments).
        {
            const LayerTools *first_lt = nullptr;
            if (m_config.print_sequence != PrintSequence::ByObject && !tool_ordering.layer_tools().empty())
                first_lt = &tool_ordering.layer_tools().front();
            for (auto &[obj_id, ext_1based] : objectExtruderMap) {
                if (ext_1based == 0)
                    continue;
                const std::map<unsigned int, unsigned int> *resolution = nullptr;
                if (first_lt)
                    resolution = &first_lt->mixed_filament_resolution;
                else if (auto obj_it = seq_mixed_resolution.find(obj_id); obj_it != seq_mixed_resolution.end())
                    resolution = &obj_it->second;
                if (resolution) {
                    auto it = resolution->find(ext_1based - 1);
                    if (it != resolution->end())
                        ext_1based = it->second + 1;
                }
            }
        }
        std::vector<std::pair<ObjectID, unsigned int>> objPrintVec;
        for (const PrintInstance* instance : print_object_instances_ordering) {
            const ObjectID& print_object_ID = instance->print_object->id();
            bool existObject = false;
            for (auto& objIDPair : objPrintVec) {
                if (print_object_ID == objIDPair.first) existObject = true;
            }
            if (!existObject && objectExtruderMap.find(print_object_ID) != objectExtruderMap.end())
                objPrintVec.push_back(std::make_pair(print_object_ID, objectExtruderMap.at(print_object_ID)));
        }
        // Multi-diameter mode (as Bambu Studio): the brim generator only visits objects whose brim filament is listed
        // here, but a coarse brim filament is not printed on the first grid layer. Append it behind the first-layer ones.
        if (this->uses_multiple_nozzle_diameters())
            for (const auto &[obj_id, filament_1based] : objPrintVec)
                if (filament_1based > 0 &&
                    std::find(printExtruders.begin(), printExtruders.end(), filament_1based - 1) == printExtruders.end())
                    printExtruders.emplace_back(filament_1based - 1);
        // Orca: Build both the old object-keyed brim map and the per-instance
        // maps used by skirt/brim groups.
        m_brimMap.clear();
        m_brimFilamentMap.clear();
        m_brimMapByInstance.clear();
        for (const auto& [object_id, filament] : objPrintVec)
            if (filament > 0)
                m_brimFilamentMap.emplace(object_id, filament - 1);
        m_first_layer_convex_hull.points.clear();
        if (this->has_brim()) {
            Polygons islands_area;
            make_brim(*this, this->make_try_cancel(), islands_area, m_brimMap,
                m_brimMapByInstance, objPrintVec, printExtruders,
                &m_objectBrimAreasByInstance);
            for (Polygon& poly_ex : islands_area)
                poly_ex.douglas_peucker(SCALED_RESOLUTION);
            for (Polygon &poly : union_(this->first_layer_islands(), islands_area))
                append(m_first_layer_convex_hull.points, std::move(poly.points));
        }

        // Belt brim: bound the first-layer convex hull by the lowest apron band, so
        // bed levelling and the initial purge line account for brim that reaches
        // ahead of every object.
        if (this->has_belt_brim()) {
            for (PrintObject *object : m_objects) {
                if (! object->has_belt_brim() || object->belt_brim_prologue().empty())
                    continue;
                const BeltBrimBand &lowest = object->belt_brim_prologue().front();
                for (const PrintInstance &instance : object->instances())
                    for (const ExPolygon &ex : lowest.areas) {
                        Polygon poly = ex.contour;
                        poly.translate(instance.shift);
                        append(m_first_layer_convex_hull.points, std::move(poly.points));
                    }
            }
        }

        // Unchanged for belt printers: _make_skirt() already returns early for them, and
        // the belt brim does not populate m_brimMapByInstance, which is what the
        // skirt/brim grouping reads.
        if (has_skirt() || has_infinite_skirt() || has_brim()) {
            // Generate skirt/brim groups after brim so per-object and draft-shield footprints
            // include brims when grouping and offsetting skirt loops.
            assert(m_skirt.empty());
            _make_skirt();
            if (m_config.print_sequence == PrintSequence::ByObject &&
                m_config.skirt_type == stPerObject &&
                this->has_shared_per_object_skirt()) {
                throw Slic3r::SlicingError(L("Per-object skirts cannot fit between the objects in By object print sequence.\n\nMove the objects farther apart, reduce brim/skirt size, switch Skirt type to Combined, or switch Print sequence to By layer."));
            }
        }

        this->finalize_first_layer_convex_hull();
        this->set_done(psSkirtBrim);
        if (m_pipeline_plugin_active) run_pipeline_hook(SlicingPipelineStepPlugin::psSkirtBrim, nullptr);

        if (time_cost_with_cache) {
            end_time = (long long)Slic3r::Utils::get_current_time_utc();
            *time_cost_with_cache = *time_cost_with_cache + end_time - start_time;
        }
    }
    //BBS
    for_each_object_step([&](PrintObject *obj) {
            return (!use_cache && need_slicing_objects.count(obj) != 0) || (use_cache && re_slicing_objects.count(obj) != 0);
        }, [&](PrintObject *obj) {
            const bool was_done = obj->is_step_done(posSimplifyPath);
            obj->simplify_extrusion_path();
            // Unlike every other seam (all inside the `if (!use_cache)` block above), this loop is
            // shared with the use_cache path (re_slicing_objects), so `!use_cache` must be checked
            // explicitly here to keep hooks from ever firing on cache-loaded (plugin-final) objects.
            if (!use_cache && m_pipeline_plugin_active && !was_done && obj->is_step_done(posSimplifyPath))
                run_pipeline_hook(SlicingPipelineStepPlugin::posSimplifyPath, obj);
        }, [](PrintObject *obj) {
            if (obj->set_started(posSimplifyPath))
                obj->set_done(posSimplifyPath);
            if (obj->set_started(posSimplifyInfill))
                obj->set_done(posSimplifyInfill);
            if (obj->set_started(posSimplifySupportPath))
                obj->set_done(posSimplifySupportPath);
        });

    // BBS
    bool has_adaptive_layer_height = false;
    for (PrintObject* obj : m_objects) {
        if (obj->model_object()->layer_height_profile.empty() == false) {
            has_adaptive_layer_height = true;
            break;
        }
    }
    if(!m_no_check /*&& !has_adaptive_layer_height*/)
    {
        using Clock                 = std::chrono::high_resolution_clock;
        auto            startTime   = Clock::now();
        std::optional<const FakeWipeTower *> wipe_tower_opt = {};
        // Orca: only a tower that is printed can collide with the objects.
        if (this->has_wipe_tower() && m_wipe_tower_data.tool_ordering.has_wipe_tower()) {
            m_fake_wipe_tower.set_pos({m_config.wipe_tower_x.get_at(m_plate_index), m_config.wipe_tower_y.get_at(m_plate_index)});
            wipe_tower_opt = std::make_optional<const FakeWipeTower *>(&m_fake_wipe_tower);
        }
        auto            conflictRes = ConflictChecker::find_inter_of_lines_in_diff_objs(m_objects, wipe_tower_opt);
        auto            endTime     = Clock::now();
        volatile double seconds     = std::chrono::duration_cast<std::chrono::milliseconds>(endTime - startTime).count() / (double) 1000;
        BOOST_LOG_TRIVIAL(info) << "gcode path conflicts check takes " << seconds << " secs.";

        m_conflict_result = conflictRes;
        if (conflictRes.has_value()) {
            BOOST_LOG_TRIVIAL(error) << boost::format("gcode path conflicts found between %1% and %2%")%conflictRes.value()._objName1 %conflictRes.value()._objName2;
        }
    }

    BOOST_LOG_TRIVIAL(info) << "Slicing process finished." << log_memory_info();

    {
        LifecycleEventContext ctx;
        ctx.id = std::to_string(m_model.id().id);
        ctx.name = get_model_name();
        ctx.code = LifecycleEvtCode::Ok;
        ctx.cancellation_check = [this]() { return canceled(); };
        fire_lifecycle_event(LifecycleEvent::SliceGeometryFinished, ctx);
    }
}

// G-code export process, running at a background thread.
// The export_gcode may die for various reasons (fails to process filename_format,
// write error into the G-code, cannot execute post-processing scripts).
// It is up to the caller to show an error message.
std::string Print::export_gcode(const std::string& path_template, GCodeProcessorResult* result, ThumbnailsGeneratorCallback thumbnail_cb)
{
    if (multi_nozzle_diameter_mode_enabled(m_full_print_config))
        if (const StringObjectException error = this->validate(); !error.string.empty())
            throw SlicingError(error.string);

    // output everything to a G-code file
    // The following call may die if the filename_format template substitution fails.
    std::string path = this->output_filepath(path_template);
    std::string message;
    if (!path.empty() && result == nullptr) {
        // Only show the path if preview_data is not set -> running from command line.
        message = L("Exporting G-code");
        message += " to ";
        message += path;
    } else
        message = L("Generating G-code");
    this->set_status(80, message);

    // The following line may die for multiple reasons.
    // Factory: use BeltGCode for belt printers, plain GCode otherwise.
    std::unique_ptr<GCode> gcode;
    if (m_config.belt_printer.value)
        gcode = std::make_unique<BeltGCode>();
    else
        gcode = std::make_unique<GCode>();
    //BBS: compute plate offset for gcode-generator
    const Vec3d origin = this->get_plate_origin();
    // IMEX firmware-managed zones: writer offset gets the IMEX shift so emitted gcode is
    // centered at bed origin; processor offset stays at plate_origin so the gcode-preview
    // visualizer renders the centered slice at the bed center rather than the prepare-view
    // zone placement. Both arms reduce to set_gcode_offset() semantics when shift is zero.
    // Derived here rather than read as pushed-in state, so an exporter reached without a
    // preceding process() (or after a config change that only invalidated psGCodeExport)
    // still emits in the frame the current config asks for.
    this->update_imex_slice_offset();
    const Vec2d imex_off = this->get_imex_slice_offset();
    gcode->set_gcode_offset_with_imex_shift(origin(0), origin(1), imex_off.x(), imex_off.y());
    gcode->do_export(this, path.c_str(), result, thumbnail_cb);
    gcode->export_layer_filaments(result);
    //BBS
    if (result != nullptr) {
        result->conflict_result = m_conflict_result;
        // Surface the slicer's per-filament nozzle grouping onto the post-slice result
        // the device GUI reads. This is the static L/R + rack subset the multi-nozzle path computes;
        // null for single-nozzle prints where nothing computes it. It is assigned after g-code
        // generation and read by no emitter, so it does not affect the emitted g-code.
        result->nozzle_group_result = this->get_layered_nozzle_group_result();
    }
    return path.c_str();
}

void Print::_make_skirt()
{
    // Belt printer: skirt is not compatible.
    if (m_config.belt_printer.value)
        return;
  
    const bool generate_skirt = this->has_skirt() || this->has_infinite_skirt();

    // First off we need to decide how tall the skirt must be.
    // The skirt_height option from config is expressed in layers, but our
    // object might have different layer heights, so we need to find the print_z
    // of the highest layer involved.
    // Note that unless has_infinite_skirt() == true
    // the actual skirt might not reach this $skirt_height_z value since the print
    // order of objects on each layer is not guaranteed and will not generally
    // include the thickest object first. It is just guaranteed that a skirt is
    // prepended to the first 'n' layers (with 'n' = skirt_height).
    // $skirt_height_z in this case is the highest possible skirt height for safety.
    coordf_t skirt_height_z = 0.;
    if (generate_skirt) {
        for (const PrintObject *object : m_objects) {
            size_t skirt_layers = this->has_infinite_skirt() ?
                object->layer_count() :
                std::min(size_t(m_config.skirt_height.value), object->layer_count());
            skirt_height_z = std::max(skirt_height_z, object->m_layers[skirt_layers-1]->print_z);
        }
    }

    struct ObjectSkirtHull {
        PrintObject* object;
        Polygon      hull;
    };

    // Orca: Build one local occupied hull per object from object/support
    // geometry up to skirt height. Instances translate this hull later.
    std::vector<ObjectSkirtHull> object_convex_hulls;
    for (PrintObject *object : m_objects) {
        Points object_points;
        // Get object layers up to skirt_height_z.
        for (const Layer *layer : object->m_layers) {
            if (generate_skirt && layer->print_z > skirt_height_z)
                break;
            for (const ExPolygon &expoly : layer->lslices)
                // Collect the outer contour points only, ignore holes for the calculation of the convex hull.
                append(object_points, expoly.contour.points);
        }
        // Get support layers up to skirt_height_z.
        for (const SupportLayer *layer : object->support_layers()) {
            if (generate_skirt && layer->print_z > skirt_height_z)
                break;
            layer->support_fills.collect_points(object_points);
        }

        object_convex_hulls.push_back({ object, Slic3r::Geometry::convex_hull(object_points) });
    }

    if (object_convex_hulls.empty())
        return;

    this->throw_if_canceled();

    // Skirt may be printed on several layers, having distinct layer heights,
    // but loops must be aligned so can't vary width/spacing
    // TODO: use each extruder's own flow
    double initial_layer_print_height = this->skirt_first_layer_height();
    Flow   flow = this->skirt_flow();
    float  spacing = flow.spacing();
    double mm3_per_mm = flow.mm3_per_mm();

    std::vector<size_t> extruders;
    std::vector<double> extruders_e_per_mm;
    {
        auto set_extruders = this->extruders();
        extruders.reserve(set_extruders.size());
        extruders_e_per_mm.reserve(set_extruders.size());
        for (auto &extruder_id : set_extruders) {
            extruders.push_back(extruder_id);
            extruders_e_per_mm.push_back(Extruder((unsigned int)extruder_id, &m_config, m_config.single_extruder_multi_material).e_per_mm(mm3_per_mm));
        }
    }

    // Initial skirt centerline offset from the occupied outline.
    // The skirt will touch the occupied outline if skirt_distance is zero.
    // Generate loops inward to outward; callers reverse them before G-code export.
    // Loop while we have less skirts than required or any extruder hasn't reached the min length if any.
    // !!! Correct object_skirt_loops function as necessery if append_skirt_loops_for_hull is changed
    auto append_skirt_loops_for_hull = [&](const Polygon& hull, ExtrusionEntityCollection& dst, bool collect_skirt_hull, const Flow *loop_flow_override = nullptr) {
        // Multi nozzle diameter: a per-object skirt is laid out for the nozzle that prints it.
        const Flow   &loop_flow    = loop_flow_override != nullptr ? *loop_flow_override : flow;
        const float   spacing      = loop_flow.spacing();
        const double  mm3_per_mm   = loop_flow.mm3_per_mm();
        float distance = float(scale_(m_config.skirt_distance.value - spacing/2.));
        std::vector<coordf_t> extruded_length(extruders.size(), 0.);
        for (size_t i = m_config.skirt_loops, extruder_idx = 0; i > 0; -- i) {
            this->throw_if_canceled();
            // Offset the skirt outside.
            distance += float(scale_(spacing));
            // Generate the skirt centerline.
            Polygon loop;
            {
                // Orca: the hull already represents the occupied outline used for this skirt.
                Polygons loops = offset(hull, distance, jtRound, float(scale_(0.1)));
                Geometry::simplify_polygons(loops, scale_(0.05), &loops);
			    if (loops.empty())
				    break;
			    loop = loops.front();
            }
            // Extrude the skirt loop.
            ExtrusionLoop eloop(elrSkirt);
            eloop.paths.emplace_back(ExtrusionPath(
                ExtrusionPath(
                    erSkirt,
                    (float)mm3_per_mm,         // this will be overridden at G-code export time
                    loop_flow.width(),
				    (float)initial_layer_print_height  // this will be overridden at G-code export time
                )));
            eloop.paths.back().polyline = Polyline3(loop.split_at_first_point());
            dst.append(eloop);
            if (m_config.min_skirt_length.value > 0) {
                // The skirt length is limited. Sum the total amount of filament length extruded, in mm.
                extruded_length[extruder_idx] += unscale<double>(loop.length()) * extruders_e_per_mm[extruder_idx];
                if (extruded_length[extruder_idx] < m_config.min_skirt_length.value) {
                    // Not extruded enough yet with the current extruder. Add another loop.
                    if (i == 1)
                        ++ i;
                } else {
                    assert(extruded_length[extruder_idx] >= m_config.min_skirt_length.value);
                    // Enough extruded with the current extruder. Extrude with the next one,
                    // until the prescribed number of skirt loops is extruded.
                    if (extruder_idx + 1 < extruders.size())
                        ++ extruder_idx;
                }
            } else {
                // The skirt length is not limited, extrude the skirt with the 1st extruder only.
            }
        }

        if (collect_skirt_hull)
            for (Polygon &poly : offset(hull, distance + 0.5f * float(scale_(spacing)), jtRound, float(scale_(0.1))))
                append(m_skirt_convex_hull, std::move(poly.points));
    };

    m_skirt.clear();
    m_skirt_brim_groups.clear();
    m_has_shared_per_object_skirt = false;
    for (const ObjectSkirtHull& object_hull : object_convex_hulls)
        object_hull.object->m_skirt.clear();

    if (m_config.skirt_type == stCombined || m_config.skirt_type == stPerObject) {
        struct SkirtBrimGroupItem {
            Points       occupied_points;
            ObjectID     object_id;
            size_t       instance_id;
            bool         emits_skirt;
        };

        // Orca: Each object instance can emit skirt/brim. Wipe tower is only an
        // obstacle here; it may merge nearby items, but does not emit anything.
        std::vector<SkirtBrimGroupItem> group_items;
        const coord_t grouping_offset = scale_(m_config.skirt_distance.value + m_config.skirt_loops.value * spacing);
        for (const ObjectSkirtHull& object_hull : object_convex_hulls) {
            PrintObject* object = object_hull.object;
            std::vector<size_t> object_item_indices;
            object_item_indices.reserve(object->instances().size());
            for (size_t instance_idx = 0; instance_idx < object->instances().size(); ++instance_idx) {
                const PrintInstance &instance = object->instances()[instance_idx];
                Points copy_points = object_hull.hull.points;
                for (Point &pt : copy_points)
                    pt += instance.shift;
                if (copy_points.size() < 3)
                    continue;

                object_item_indices.push_back(group_items.size());
                group_items.push_back({ std::move(copy_points), object->id(), instance_idx, true });
            }

            for (size_t item_idx : object_item_indices) {
                const ObjectInstanceID key{ object->id(), group_items[item_idx].instance_id };
                if (auto instance_brim_it = m_objectBrimAreasByInstance.find(key); instance_brim_it != m_objectBrimAreasByInstance.end())
                    for (const ExPolygon& area : instance_brim_it->second)
                        append(group_items[item_idx].occupied_points, area.contour.points);
            }
        }

        // Orca: the wipe tower contributes occupied area, but does not emit a skirt by itself.
        Points wipe_tower_points = this->first_layer_wipe_tower_corners();
        if (wipe_tower_points.size() >= 3)
            group_items.push_back({ std::move(wipe_tower_points), ObjectID(), size_t(-1), false });

        std::vector<size_t> parent(group_items.size());
        std::iota(parent.begin(), parent.end(), 0);
        // Orca: Use union-find so touching items can be merged while scanning.
        auto find_parent = [&parent](size_t idx) {
            while (parent[idx] != idx) {
                parent[idx] = parent[parent[idx]];
                idx = parent[idx];
            }
            return idx;
        };
        auto unite = [&parent, &find_parent](size_t a, size_t b) {
            a = find_parent(a);
            b = find_parent(b);
            if (a != b)
                parent[b] = a;
        };

        // Orca: Combined skirt starts with all items in the same group.
        if (m_config.skirt_type == stCombined && !group_items.empty())
            for (size_t i = 1; i < group_items.size(); ++i)
                unite(0, i);

        auto build_skirt_brim_groups = [&]() {
            struct SkirtBrimGroupData {
                Points                                           points;
                std::vector<ObjectInstanceID>                    instances;
                bool                                             emits_skirt = false;
            };

            std::map<size_t, SkirtBrimGroupData> grouped;
            for (size_t i = 0; i < group_items.size(); ++i) {
                SkirtBrimGroupData& group = grouped[find_parent(i)];
                append(group.points, group_items[i].occupied_points);
                if (group_items[i].object_id.valid())
                    group.instances.push_back({ group_items[i].object_id, group_items[i].instance_id });
                group.emits_skirt = group.emits_skirt || group_items[i].emits_skirt;
            }
            return grouped;
        };

        bool groups_changed = m_config.skirt_type == stPerObject;
        while (groups_changed) {
            groups_changed = false;
            auto grouped_points = build_skirt_brim_groups();
            std::vector<std::pair<size_t, Polygon>> group_envelopes;
            for (const auto& [root, group] : grouped_points) {
                if (group.points.size() < 3)
                    continue;

                // Orca: Only skirt-emitting groups are expanded by skirt distance;
                // obstacle-only groups stay at their occupied outline.
                Polygon envelope = Geometry::convex_hull(group.points);
                if (group.emits_skirt) {
                    // Orca: If the expanded skirt outline touches another group
                    // or obstacle, merge them and run the pass again.
                    Polygons envelopes = offset(envelope, grouping_offset, jtRound, float(scale_(0.1)));
                    if (envelopes.empty())
                        continue;
                    envelope = std::move(envelopes.front());
                }
                group_envelopes.emplace_back(root, std::move(envelope));
            }

            for (size_t i = 0; i < group_envelopes.size(); ++i) {
                for (size_t j = i + 1; j < group_envelopes.size(); ++j) {
                    const size_t root_i = find_parent(group_envelopes[i].first);
                    const size_t root_j = find_parent(group_envelopes[j].first);
                    if (root_i != root_j && !intersection(group_envelopes[i].second, group_envelopes[j].second).empty()) {
                        unite(root_i, root_j);
                        groups_changed = true;
                    }
                }
            }
        }

        std::vector<std::vector<BedExcludeRegion>> brim_exclusion_regions;
        if (has_bed_exclude_volumes(m_config)) {
            brim_exclusion_regions = translated_bed_exclusion_volumes_by_extruder(*this);
            for (std::vector<BedExcludeRegion> &regions : brim_exclusion_regions)
                regions.erase(std::remove_if(regions.begin(), regions.end(),
                    [](const BedExcludeRegion &region) { return !region.is_collision_volume(); }), regions.end());
        }
        const bool has_brim_exclusions = std::any_of(
            brim_exclusion_regions.begin(), brim_exclusion_regions.end(),
            [](const std::vector<BedExcludeRegion> &regions) { return !regions.empty(); });
        const bool has_nozzle_specific_brim_exclusions = has_brim_exclusions &&
            active_bed_exclude_volume_mode(m_config) != BedExcludeVolumeMode::Shared;

        auto make_brims_for_skirt_brim_group =
            [this, &brim_exclusion_regions, has_nozzle_specific_brim_exclusions]
            (const std::vector<ObjectInstanceID>& group_instances) {
            std::vector<SkirtBrimGroup::Brim> brims;
            std::vector<ObjectInstanceID> brim_instances;
            for (const ObjectInstanceID& instance : group_instances) {
                const auto brim_it = m_brimMapByInstance.find(instance);
                if (brim_it != m_brimMapByInstance.end() && !brim_it->second.empty())
                    brim_instances.push_back(instance);
            }

            auto brim_filament = [this](const ObjectInstanceID& instance) -> std::optional<unsigned int> {
                const auto it = m_brimFilamentMap.find(instance.object_id);
                return it == m_brimFilamentMap.end() ? std::nullopt :
                    std::optional<unsigned int>(it->second);
            };
            auto compatible_brim_nozzles =
                [this, &brim_filament, &brim_exclusion_regions, has_nozzle_specific_brim_exclusions]
                (const ObjectInstanceID& first, const ObjectInstanceID& second) {
                    // A brim with a chosen filament is only combined with brims chosen the same.
                    const int first_chosen  = get_object(first.object_id)->config().brim_filament_id.value;
                    const int second_chosen = get_object(second.object_id)->config().brim_filament_id.value;
                    if (first_chosen > 0 || second_chosen > 0)
                        return first_chosen == second_chosen;
                    // Multi-diameter mode: a combined brim is one extrusion of one nozzle at one height.
                    if (this->uses_multiple_nozzle_diameters()) {
                        const PrintObject *first_object  = get_object(first.object_id);
                        const PrintObject *second_object = get_object(second.object_id);
                        if (first_object->object_brim_filament != second_object->object_brim_filament ||
                            std::abs(first_object->object_brim_print_z - second_object->object_brim_print_z) > EPSILON)
                            return false;
                    }
                    if (!has_nozzle_specific_brim_exclusions)
                        return true;
                    const std::optional<unsigned int> first_filament = brim_filament(first);
                    const std::optional<unsigned int> second_filament = brim_filament(second);
                    return first_filament.has_value() && second_filament.has_value() &&
                        bed_exclusion_physical_extruders(
                            *this, { *first_filament, *second_filament },
                            brim_exclusion_regions.size(), 0).size() == 1;
                };

            const bool combine_group_brims = m_config.combine_brims && brim_instances.size() > 1;
            if (!combine_group_brims) {
                for (const ObjectInstanceID& instance : brim_instances) {
                    const std::optional<unsigned int> filament = brim_filament(instance);
                    if (filament.has_value())
                        brims.push_back({ m_brimMapByInstance.at(instance), { instance }, *filament });
                }
                return brims;
            }

            std::vector<size_t> brim_parent(brim_instances.size());
            std::iota(brim_parent.begin(), brim_parent.end(), 0);
            auto find_brim_parent = [&brim_parent](size_t idx) {
                while (brim_parent[idx] != idx) {
                    brim_parent[idx] = brim_parent[brim_parent[idx]];
                    idx = brim_parent[idx];
                }
                return idx;
            };
            auto unite_brims = [&brim_parent, &find_brim_parent](size_t a, size_t b) {
                a = find_brim_parent(a);
                b = find_brim_parent(b);
                if (a != b)
                    brim_parent[b] = a;
            };

            const coord_t brim_contact_distance = coord_t(brim_flow().scaled_spacing() * 2.);
            for (size_t i = 0; i < brim_instances.size(); ++i) {
                const auto area_i = m_objectBrimAreasByInstance.find(brim_instances[i]);
                if (area_i == m_objectBrimAreasByInstance.end())
                    continue;
                for (size_t j = i + 1; j < brim_instances.size(); ++j) {
                    const auto area_j = m_objectBrimAreasByInstance.find(brim_instances[j]);
                    if (area_j != m_objectBrimAreasByInstance.end() &&
                        compatible_brim_nozzles(brim_instances[i], brim_instances[j]) &&
                        !intersection_ex(offset_ex(area_i->second, brim_contact_distance, jtRound, SCALED_RESOLUTION), area_j->second).empty())
                        unite_brims(i, j);
                }
            }

            std::map<size_t, std::vector<ObjectInstanceID>> combined_brim_ids;
            for (size_t i = 0; i < brim_instances.size(); ++i)
                combined_brim_ids[find_brim_parent(i)].push_back(brim_instances[i]);

            for (const auto& [_, instances] : combined_brim_ids) {
                const std::optional<unsigned int> filament = brim_filament(instances.front());
                if (!filament.has_value())
                    continue;
                if (instances.size() == 1) {
                    const ObjectInstanceID& instance = instances.front();
                    brims.push_back({ m_brimMapByInstance.at(instance), { instance }, *filament });
                    continue;
                }

                ExPolygons combined_area;
                for (const ObjectInstanceID& instance : instances)
                    expolygons_append(combined_area, m_objectBrimAreasByInstance.at(instance));
                combined_area = union_ex(combined_area);
                const float scaled_resolution  = float(scaled(m_config.resolution.value));
                const float brim_cleanup_delta = std::max(scaled_resolution, float(SCALED_EPSILON));
                combined_area = offset2_ex(combined_area, brim_cleanup_delta, -brim_cleanup_delta, jtRound, scaled_resolution);

                // The group has one known physical nozzle. Clip after union and
                // cleanup so the geometry consumed by path generation remains
                // valid for the exact filament recorded on the combined brim.
                const std::vector<size_t> physical_extruders = bed_exclusion_physical_extruders(
                    *this, { *filament }, brim_exclusion_regions.size(), 0);
                const coord_t width_spacing_delta = std::max<coord_t>(
                    0, brim_flow().scaled_width() - brim_flow().scaled_spacing());
                const coord_t exclusion_clearance =
                    (width_spacing_delta + 1) / 2 + coord_t(SCALED_EPSILON);
                const ExPolygons exclusions = active_bed_exclusion_footprints(
                    brim_exclusion_regions, physical_extruders, 0.0,
                    std::max(0.0, skirt_first_layer_height()), Point(0, 0), exclusion_clearance);
                if (!exclusions.empty())
                    combined_area = diff_ex(combined_area, exclusions);
                if (combined_area.empty())
                    continue;

                Polygons islands_area;
                const Flow combined_flow = this->multi_diameter_brim_flow(*get_object(instances.front().object_id), *filament + 1);
                brims.push_back({ makeBrimInfillFromPlateCoordinates(combined_area, *this, islands_area, &combined_flow),
                                  instances, *filament });
            }

            return brims;
        };

        auto grouped_points = build_skirt_brim_groups();
        for (auto& [_, group] : grouped_points) {
            if (!group.emits_skirt || group.points.size() < 3)
                continue;
            if (generate_skirt && m_config.skirt_type == stPerObject && group.instances.size() > 1)
                m_has_shared_per_object_skirt = true;
            // Orca: Group points already include the occupied outline, so don't
            // add skirt distance here again.
            ExtrusionEntityCollection group_skirt;
            // Multi nozzle diameter: a per-object skirt is printed by its object's brim (first layer) filament; when
            // every object of the group prints it with one nozzle size, the loops get that nozzle's width.
            std::optional<Flow> group_skirt_flow;
            if (generate_skirt && m_config.skirt_type == stPerObject && this->uses_multiple_nozzle_diameters()) {
                double       group_nozzle   = 0.;
                unsigned int group_filament = 0;
                bool         uniform        = ! group.instances.empty();
                for (const ObjectInstanceID &instance : group.instances) {
                    const auto object_it = std::find_if(m_objects.begin(), m_objects.end(),
                                                        [&instance](const PrintObject *o) { return o->id() == instance.object_id; });
                    if (object_it == m_objects.end()) {
                        uniform = false;
                        break;
                    }
                    const PrintObject *object   = *object_it;
                    unsigned int       filament = object->object_brim_filament > 0 ? (unsigned int) object->object_brim_filament : 0;
                    if (filament == 0) {
                        const std::vector<unsigned int> object_extruders = object->object_extruders();
                        filament = object_extruders.empty() ? 0 : object_extruders.front() + 1;
                    }
                    const double nozzle = filament > 0 ? nozzle_diameter_for_filament(m_config, int(filament), this->filament_map_assigns_tools()) : 0.;
                    if (nozzle < EPSILON || (group_filament != 0 && std::abs(nozzle - group_nozzle) > EPSILON)) {
                        uniform = false;
                        break;
                    }
                    group_nozzle   = nozzle;
                    group_filament = filament;
                }
                if (uniform && group_filament != 0)
                    group_skirt_flow = this->skirt_flow_for_filament(group_filament);
            }
            if (generate_skirt)
                append_skirt_loops_for_hull(Geometry::convex_hull(group.points), group_skirt, true, group_skirt_flow ? &*group_skirt_flow : nullptr);
            std::vector<SkirtBrimGroup::Brim> group_brims = make_brims_for_skirt_brim_group(group.instances);
            if (!group_skirt.empty()) {
                group_skirt.reverse();
                // Orca: Keep m_skirt filled for code that still reads a flat
                // skirt collection.
                m_skirt.append(group_skirt.entities);
            }
            if (!group_skirt.empty() || !group_brims.empty())
                m_skirt_brim_groups.push_back({ std::move(group_skirt), std::move(group.instances), std::move(group_brims) });
        }
    }
}

Polygons Print::first_layer_islands() const
{
    Polygons islands;
    for (PrintObject *object : m_objects) {
        Polygons object_islands;
        for (ExPolygon &expoly : object->m_layers.front()->lslices)
            object_islands.push_back(expoly.contour);
        if (!object->support_layers().empty()) {
            if (object->support_layers().front()->support_type==stInnerNormal)
                object->support_layers().front()->support_fills.polygons_covered_by_spacing(object_islands, float(SCALED_EPSILON));
            else if(object->support_layers().front()->support_type==stInnerTree) {
                ExPolygons &expolys_first_layer = object->m_support_layers.front()->lslices;
                for (ExPolygon &expoly : expolys_first_layer) { object_islands.push_back(expoly.contour); }
            }
        }
        islands.reserve(islands.size() + object_islands.size() * object->instances().size());
        for (const PrintInstance &instance : object->instances())
            for (Polygon &poly : object_islands) {
                islands.push_back(poly);
                islands.back().translate(instance.shift);
            }
    }
    return islands;
}

Points Print::first_layer_wipe_tower_corners(bool check_wipe_tower_existance) const
{
    Points corners;
    if (check_wipe_tower_existance && (!has_wipe_tower() || m_wipe_tower_data.tool_changes.empty()))
        return corners;
    {
        double width = m_wipe_tower_data.bbx.max.x() - m_wipe_tower_data.bbx.min.x();
        double depth = m_wipe_tower_data.bbx.max.y() -m_wipe_tower_data.bbx.min.y();
        Vec2d  pt0   = m_wipe_tower_data.bbx.min + m_wipe_tower_data.rib_offset.cast<double>();
        
        // First the corners.
        std::vector<Vec2d> pts = { pt0,
                                   Vec2d(pt0.x()+width, pt0.y()),
                                   Vec2d(pt0.x()+width, pt0.y()+depth),
                                   Vec2d(pt0.x(),pt0.y()+depth)
                                 };

        // Now the stabilization cone, which only a Type2 tower with a cone wall prints.
        Vec2d center = (pts[0] + pts[2])/2.;
        const bool   has_cone   = wipe_tower_type() == WipeTowerType::Type2 && m_config.wipe_tower_wall_type.value == WipeTowerWallType::wtwCone;
        const double cone_angle = has_cone ? m_config.wipe_tower_cone_angle.value : 0.;
        const auto [cone_R, cone_x_scale] = WipeTower2::get_wipe_tower_cone_base(m_config.prime_tower_width, m_wipe_tower_data.height, m_wipe_tower_data.depth, cone_angle);
        double r = cone_R + m_wipe_tower_data.brim_width;
        for (double alpha = 0.; alpha<2*M_PI; alpha += M_PI/20.)
            pts.emplace_back(center + r*Vec2d(std::cos(alpha)/cone_x_scale, std::sin(alpha)));

        for (Vec2d& pt : pts) {
            pt = Eigen::Rotation2Dd(Geometry::deg2rad(m_config.wipe_tower_rotation_angle.value)) * pt;
            //Orca: offset the wipe tower to the plate origin
            pt += Vec2d(m_config.wipe_tower_x.get_at(m_plate_index) + m_origin(0), m_config.wipe_tower_y.get_at(m_plate_index) + m_origin(1));
            corners.emplace_back(Point(scale_(pt.x()), scale_(pt.y())));
        }
    }
    return corners;
}

// IMEX firmware-managed zones: derive the slice-time XY shift from the config that has
// already been applied to this Print, so the engine never has to be told what it can work
// out. Deriving it here rather than taking a push from PartPlate is what makes a headless
// slice correct: the CLI builds a PartPlateList but drives no plater, so nothing ever ran
// the GUI-side handoff and the shift silently stayed at zero while the mode G-code told the
// firmware to fan copies out — parts in the wrong place, no diagnostic.
//
// Inputs, all reachable without a GUI:
//   * m_full_print_config — the printer preset's IMEX keys, read from the full config so this
//     sees the same values the preset holds whichever representation carries them.
//   * the plate's `imex_parallel_mode`, read off the object config. That is the same source
//     GCode.cpp and validate() resolve the active mode from (the plate's own config is
//     merged into the full config before apply() by BackgroundSlicingProcess in the GUI and
//     by CLI_Main in the CLI), so the shift can never disagree with the mode actually
//     emitted. compute_imex_zone_layout() yields no zones for a mode the printer does not
//     define, matching GCode.cpp's fallback to Primary for an unresolved mode name.
//   * printable_area — the bed in PLATE-LOCAL mm. This must not be the plate's world-frame
//     outline: translate_to_print_space() and the writer offset already subtract m_origin,
//     so an offset carrying the plate origin would subtract it twice and put every plate
//     but the first one a full plate stride out.
//
// A non-IMEX printer, or one with firmware-managed zones off, costs two bool reads and
// keeps m_imex_slice_offset at exactly Vec2d::Zero() — which is what keeps its G-code
// byte-identical.
void Print::update_imex_slice_offset()
{
    m_imex_slice_offset = Vec2d::Zero();
    if (!m_config.is_imex.value || !m_config.imex_firmware_managed_zones.value || m_objects.empty())
        return;

    // Already the resolved plate-or-process mode: the plate config overrides the process
    // preset's key on the way in, exactly as PartPlate::get_imex_mode() prefers the plate.
    const std::string& active_mode = m_objects.front()->config().imex_parallel_mode.value;
    const ImexZoneLayout layout    = compute_imex_zone_layout(m_full_print_config, active_mode,
                                                              std::string(),
                                                              get_extents(m_config.printable_area.values));
    // Empty / Primary mode and an empty layout both come back as Vec2d::Zero() here.
    m_imex_slice_offset = compute_imex_slice_offset(true, active_mode, layout.primary_zone_box);
}

//SoftFever
// "Print space" is the frame the emitted gcode uses. IMEX firmware-managed mode
// shifts that frame by `m_imex_slice_offset` (the primary zone center in plate-local
// coords) so the centered slice can be fanned out by firmware. Offset is zero in
// every other case → identical behavior for non-firmware-managed printers.
Vec2d Print::translate_to_print_space(const Vec2d &point) const {
    //const BoundingBoxf bed_bbox(config().printable_area.values);
    return Vec2d(point(0) - m_origin(0) - m_imex_slice_offset.x(),
                 point(1) - m_origin(1) - m_imex_slice_offset.y());
}

Vec2d Print::translate_to_print_space(const Point &point) const {
    return Vec2d(unscaled(point.x()) - m_origin(0) - m_imex_slice_offset.x(),
                 unscaled(point.y()) - m_origin(1) - m_imex_slice_offset.y());
}

FilamentTempType Print::get_filament_temp_type(const std::string& filament_type)
{
    // Range-based classification only: do not use filament_info.json.
    int min_temp, max_temp;
    if (MaterialType::get_temperature_range(filament_type, min_temp, max_temp)) {
        if (max_temp <= 250)
            return FilamentTempType::LowTemp;
        else if (max_temp < 280)
            return FilamentTempType::HighLowCompatible;
        else
            return FilamentTempType::HighTemp;
    }

    return Undefine;
}

int Print::get_hrc_by_nozzle_type(const NozzleType&type)
{
    static std::map<std::string, int>nozzle_type_to_hrc;
    if (nozzle_type_to_hrc.empty()) {
        fs::path file_path = fs::path(resources_dir()) / "info" / "nozzle_info.json";
        boost::nowide::ifstream in(file_path.string());
        //std::ifstream in(file_path.string());
        json j;
        try {
            j = json::parse(in);
            in.close();
            for (const auto& elem : j["nozzle_hrc"].items())
                nozzle_type_to_hrc[elem.key()] = elem.value();
        }
        catch (const json::parse_error& err) {
            in.close();
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": parse " << file_path.string() << " got a nlohmann::detail::parse_error, reason = " << err.what();
            nozzle_type_to_hrc = {
                {"hardened_steel",55},
                {"stainless_steel",20},
                {"tungsten_carbide", 85},
                {"brass",2},
                {"undefine",0}
            };
        }
    }
    auto iter = nozzle_type_to_hrc.find(NozzleTypeEumnToStr[type]);
    if (iter != nozzle_type_to_hrc.end())
        return iter->second;
    //0 represents undefine
    return 0;
}

std::vector<std::string> Print::get_incompatible_filaments_by_nozzle(const float nozzle_diameter, const std::optional<NozzleVolumeType> nozzle_volume_type)
{
    static std::map<std::string, std::map<std::string, std::vector<std::string>>> incompatible_filaments;
    if(incompatible_filaments.empty()){
        fs::path file_path = fs::path(resources_dir()) / "info" / "nozzle_incompatibles.json";
        boost::nowide::ifstream in(file_path.string());
        json j;
        try {
            j = json::parse(in);
            for(auto& [volume_type, diameter_list] : j["incompatible_nozzles"].items()) {
                for(auto& [diameter, filaments]: diameter_list.items()){
                    incompatible_filaments[volume_type][diameter] = filaments.get<std::vector<std::string>>();
                }
            }
        }
        catch(const json::parse_error& err){
            in.close();
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": parse " << file_path.string() << " got a nlohmann::detail::parse_error, reason = " << err.what();

            incompatible_filaments[get_nozzle_volume_type_string(NozzleVolumeType::nvtHighFlow)] = {};
            incompatible_filaments[get_nozzle_volume_type_string(NozzleVolumeType::nvtStandard)] = {};
        }
    }
    std::ostringstream oss;
    oss << std::fixed << std::setprecision(1) << nozzle_diameter;
    std::string diameter_str = oss.str();

    if(nozzle_volume_type.has_value()){
        return incompatible_filaments[get_nozzle_volume_type_string(nozzle_volume_type.value())][diameter_str];
    }

    std::vector<std::string> incompatible_filaments_list;
    for(auto& [volume_type, diameter_list] : incompatible_filaments){
        auto iter = diameter_list.find(diameter_str);
        if(iter != diameter_list.end()){
            append(incompatible_filaments_list, iter->second);
        }
    }
    return incompatible_filaments_list;
}

void Print::finalize_first_layer_convex_hull()
{
    append(m_first_layer_convex_hull.points, m_skirt_convex_hull);
    if (m_first_layer_convex_hull.empty()) {
        // Neither skirt nor brim was extruded. Collect points of printed objects from 1st layer.
        for (Polygon &poly : this->first_layer_islands())
            append(m_first_layer_convex_hull.points, std::move(poly.points));
    }
    append(m_first_layer_convex_hull.points, this->first_layer_wipe_tower_corners());
    m_first_layer_convex_hull = Geometry::convex_hull(m_first_layer_convex_hull.points);
}

void Print::update_filament_maps_to_config(std::vector<int> f_maps, std::vector<int> f_volume_maps, std::vector<int> f_nozzle_maps)
{
    if ((m_config.filament_map.values != f_maps) || (m_config.filament_volume_map.values != f_volume_maps) || (m_config.filament_nozzle_map.values != f_nozzle_maps))
    {
        BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": filament maps changed after pre-slicing.");
        m_ori_full_print_config.option<ConfigOptionInts>("filament_map", true)->values = f_maps;
        m_config.filament_map.values = f_maps;

        if (!f_volume_maps.empty()) {
            m_ori_full_print_config.option<ConfigOptionInts>("filament_volume_map", true)->values = f_volume_maps;
            m_config.filament_volume_map.values = f_volume_maps;
        }
        else {
            m_ori_full_print_config.option<ConfigOptionInts>("filament_volume_map", true)->values.resize(f_maps.size(), nvtStandard);
            m_config.filament_volume_map.values.resize(f_maps.size(), nvtStandard);
        }

        if (!f_nozzle_maps.empty()) {
            m_ori_full_print_config.option<ConfigOptionInts>("filament_nozzle_map", true)->values = f_nozzle_maps;
            m_config.filament_nozzle_map.values = f_nozzle_maps;
        }
    }

    {
        int extruder_count = 1, extruder_volume_type_count = 1;
        bool support_multi = m_ori_full_print_config.support_different_extruders(extruder_count);
        // Orca: resolve the filament variants wherever Print::apply does, a multi-variant filament
        // on a single-variant printer included.
        const bool expand_filaments = (extruder_count > 1) || support_multi || m_ori_full_print_config.has_multi_variant_filament();
        std::vector<std::vector<NozzleVolumeType>> nozzle_volume_types;
        extruder_volume_type_count = m_ori_full_print_config.get_extruder_nozzle_volume_count(extruder_count, nozzle_volume_types);

        //filament_map_2
        // Orca: seed with 0-based extruder indices so the override keying below degenerates to the
        // plain per-extruder slot when the rebuild loop is skipped; the loop overwrites every
        // entry when it runs.
        m_config.filament_map_2.values = f_maps;
        for (auto& v : m_config.filament_map_2.values)
            --v;
        auto opt_extruder_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(m_ori_full_print_config.option("extruder_type"));
        auto opt_nozzle_volume_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(m_ori_full_print_config.option("nozzle_volume_type"));
        // Orca: the loop tolerates configs without the extruder options (unit tests, degenerate
        // presets); the backfill and the override are bounds-checked because the change block above
        // is skipped when the maps are unchanged, in which case the stored map may be shorter than
        // the filament count.
        auto* ori_volume_map = m_ori_full_print_config.option<ConfigOptionInts>("filament_volume_map", true);
        for (int index = 0; opt_extruder_type && opt_nozzle_volume_type && index < f_maps.size(); index++)
        {
            ExtruderType extruder_type = (ExtruderType)(opt_extruder_type->get_at(f_maps[index] - 1));
            NozzleVolumeType nozzle_volume_type = (NozzleVolumeType)(opt_nozzle_volume_type->get_at(f_maps[index] - 1));
            if (f_volume_maps.empty()) {
                // No per-filament map supplied: backfill from the extruder's own volume type.
                if (m_config.filament_volume_map.values.size() > index)
                    m_config.filament_volume_map.values[index] = nozzle_volume_type;
                if (ori_volume_map->values.size() > index)
                    ori_volume_map->values[index] = nozzle_volume_type;
            }
            else if ((extruder_volume_type_count > extruder_count) && (m_config.filament_volume_map.values.size() > index))
                nozzle_volume_type = (NozzleVolumeType)(m_config.filament_volume_map.values[index]);
            // Orca: when the process variant columns cannot be matched (degenerate
            // print_extruder_id), key the override by plain extruder index like the seeding
            // above instead of poisoning the map with -1.
            int slot_index = m_ori_full_print_config.get_index_for_extruder(f_maps[index], "print_extruder_id", extruder_type, nozzle_volume_type, "print_extruder_variant");
            m_config.filament_map_2.values[index] = slot_index >= 0 ? slot_index : f_maps[index] - 1;
        }

        m_full_print_config = m_ori_full_print_config;
        std::set<std::string> filament_keys = filament_options_with_variant;
        filament_keys.insert("filament_self_index");
        if (expand_filaments)
            m_full_print_config.update_values_to_printer_extruders_for_multiple_filaments(m_full_print_config, extruder_count, extruder_volume_type_count, filament_keys,  "filament_self_index", "filament_extruder_variant");

        // m_full_print_config was just rebuilt from m_ori_full_print_config, the pre-enforcement snapshot,
        // so enforce its per-N arrays here.
        m_full_print_config.enforce_cardinality();

        const std::vector<std::string> &extruder_retract_keys = print_config_def.extruder_retract_keys();
        const std::string               filament_prefix       = "filament_";
        t_config_option_keys            print_diff;
        DynamicPrintConfig              filament_overrides;
        for (auto& opt_key: extruder_retract_keys)
        {
            const ConfigOption *opt_new_filament = m_full_print_config.option(filament_prefix + opt_key);
            const ConfigOption *opt_new_machine = m_full_print_config.option(opt_key);
            const ConfigOption *opt_old_machine = m_config.option(opt_key);

            if (opt_new_filament)
                compute_filament_override_value(opt_key, opt_old_machine, opt_new_machine, opt_new_filament, m_full_print_config, print_diff, filament_overrides, m_config.filament_map_2.values);
        }

        if (expand_filaments) {
            t_config_option_keys keys(filament_options_with_variant.begin(), filament_options_with_variant.end());
            keys.push_back("filament_self_index");
            m_config.apply_only(m_full_print_config, keys, true);
        }
        if (!print_diff.empty()) {
            m_placeholder_parser.apply_config(filament_overrides);
            m_config.apply(filament_overrides);
        }
    }
    update_filament_self_index_cache();
    m_has_auto_filament_map_result = true;
}

bool Print::collect_filament_variant_uses(const MultiNozzleUtils::LayeredNozzleGroupResult& group_result,
                                          const DynamicPrintConfig& config,
                                          std::unordered_map<int, std::vector<FilamentVariantUse>>& uses) const
{
    auto opt_filament_type = config.option<ConfigOptionStrings>("filament_type");
    auto opt_extruder_type = dynamic_cast<const ConfigOptionEnumsGeneric*>(config.option("extruder_type"));
    if (!opt_filament_type || !opt_extruder_type)
        return false;

    const size_t filament_count = opt_filament_type->values.size();
    const size_t extruder_count = opt_extruder_type->values.size();
    auto add_use = [&](std::set<FilamentVariantUse> &variant_set, const MultiNozzleUtils::NozzleInfo &nozzle) {
        // Orca: a persisted result can outlive a printer swap; never index the extruder
        // arrays with a stale nozzle record.
        if (nozzle.extruder_id < 0 || static_cast<size_t>(nozzle.extruder_id) >= extruder_count)
            return;
        FilamentVariantUse use;
        use.extruder_type      = static_cast<ExtruderType>(opt_extruder_type->get_at(nozzle.extruder_id));
        use.nozzle_volume_type = nozzle.volume_type;
        use.extruder_id        = nozzle.extruder_id;
        variant_set.insert(use);
    };
    for (size_t f_index = 0; f_index < filament_count; ++f_index) {
        std::set<FilamentVariantUse> variant_set;
        for (const MultiNozzleUtils::NozzleInfo &nozzle : group_result.get_nozzles_for_filament(static_cast<int>(f_index)))
            add_use(variant_set, nozzle);
        // A filament the plan never routes (not printed) still needs a deterministic slot: take
        // its default-map assignment from the result itself, so both the slice-time write-back
        // and the apply-time reproduction resolve the same slot even when the surrounding
        // filament_map has not round-tripped through the plate config in between.
        if (variant_set.empty()) {
            if (auto default_nozzle = group_result.get_nozzle_for_filament(static_cast<int>(f_index), -1); default_nozzle.has_value())
                add_use(variant_set, *default_nozzle);
        }
        // Filaments still without a variant stay absent from the map: the slot rebuild then
        // resolves them from their static filament_map / filament_volume_map assignment.
        if (!variant_set.empty())
            uses[static_cast<int>(f_index)] = std::vector<FilamentVariantUse>(variant_set.begin(), variant_set.end());
    }
    return true;
}

void Print::update_to_config_by_nozzle_group_result(const MultiNozzleUtils::LayeredNozzleGroupResult& group_result)
{
    std::vector<int> derived_maps = group_result.get_extruder_map(false); // 1-based
    if (derived_maps.empty())
        return;

    if (!group_result.is_support_dynamic_nozzle_map()) {
        // No filament actually migrated between nozzles, so the plan reduces to a single
        // grouping: write all maps like the static paths do, and the next apply re-derives
        // identical slots from the written maps.
        std::vector<int> base_filament_map = m_config.filament_map.values;
        if (base_filament_map.size() != derived_maps.size())
            base_filament_map.assign(derived_maps.size(), 1);
        std::vector<int> base_volume_map = m_config.filament_volume_map.values;
        if (base_volume_map.size() != derived_maps.size())
            base_volume_map.assign(derived_maps.size(), (int)nvtStandard);
        const std::vector<unsigned int> used_filaments = group_result.get_used_filaments();
        update_filament_maps_to_config(FilamentGroupUtils::update_used_filament_values(base_filament_map, derived_maps, used_filaments),
                                       FilamentGroupUtils::update_used_filament_values(base_volume_map, group_result.get_volume_map(), used_filaments),
                                       group_result.get_nozzle_map());
        return;
    }

    // Orca: keep the coarse per-filament extruder map published even though the per-layer truth
    // lives in the grouping result: the pre-export consumers, the plate read-back after slicing
    // and the preview panel all key on filament_map. The write is direct — the full map
    // write-back's single-slot rebuild would undo the per-variant expansion below.
    m_ori_full_print_config.option<ConfigOptionInts>("filament_map", true)->values = derived_maps;
    m_config.filament_map.values = derived_maps;

    std::unordered_map<int, std::vector<FilamentVariantUse>> filament_variant_uses;
    if (!collect_filament_variant_uses(group_result, m_ori_full_print_config, filament_variant_uses)) {
        // Degenerate config (no filament/extruder typing): fall back to the single-slot
        // write-back so the maps and overrides stay coherent.
        update_filament_maps_to_config(derived_maps);
        return;
    }

    int extruder_count = 1, extruder_volume_type_count = 1;
    m_ori_full_print_config.support_different_extruders(extruder_count);
    std::vector<std::vector<NozzleVolumeType>> nozzle_volume_types;
    extruder_volume_type_count = m_ori_full_print_config.get_extruder_nozzle_volume_count(extruder_count, nozzle_volume_types);

    // Note: filament_map_2 keeps its apply-time (static) derivation here; the per-slot machine
    // indices below key the override merge instead, so nothing on this path reads it. Its other
    // consumers are the three-map write-back (which recomputes it) and the diagnostic copy in
    // the g-code header; the time estimator resolves per-(extruder x volume-type) machine limits
    // from the live nozzle occupancy instead (see GCodeProcessor::get_machine_config_idx).
    m_full_print_config = m_ori_full_print_config;
    std::set<std::string> filament_keys = filament_options_with_variant;
    filament_keys.insert("filament_self_index");
    std::vector<int> slot_machine_indices;
    m_full_print_config.update_filament_config_values_for_multiple_extruders(m_full_print_config, filament_variant_uses,
                                                                             extruder_count, extruder_volume_type_count,
                                                                             filament_keys, "filament_self_index", "filament_extruder_variant",
                                                                             &slot_machine_indices);
    // Rebuilt from the pre-enforcement snapshot, so size its per-N arrays like the static branch above.
    m_full_print_config.enforce_cardinality();

    const std::vector<std::string> &extruder_retract_keys = print_config_def.extruder_retract_keys();
    const std::string               filament_prefix       = "filament_";
    t_config_option_keys            print_diff;
    DynamicPrintConfig              filament_overrides;
    for (auto& opt_key: extruder_retract_keys)
    {
        const ConfigOption *opt_new_filament = m_full_print_config.option(filament_prefix + opt_key);
        const ConfigOption *opt_new_machine = m_full_print_config.option(opt_key);
        const ConfigOption *opt_old_machine = m_config.option(opt_key);

        if (opt_new_filament)
            compute_filament_override_value(opt_key, opt_old_machine, opt_new_machine, opt_new_filament, m_full_print_config, print_diff, filament_overrides, slot_machine_indices);
    }

    {
        t_config_option_keys keys(filament_options_with_variant.begin(), filament_options_with_variant.end());
        keys.push_back("filament_self_index");
        m_config.apply_only(m_full_print_config, keys, true);
    }
    if (!print_diff.empty()) {
        m_placeholder_parser.apply_config(filament_overrides);
        m_config.apply(filament_overrides);
    }

    update_filament_self_index_cache();
    m_has_auto_filament_map_result = true;
}

void Print::apply_config_for_render(const DynamicConfig &config)
{
    m_config.apply(config);
}

std::vector<int> Print::get_filament_maps() const
{
    return m_config.filament_map.values;
}

std::vector<int> Print::get_filament_nozzle_maps() const
{
    return m_config.filament_nozzle_map.values;
}

std::vector<int> Print::get_filament_volume_maps() const
{
    return m_config.filament_volume_map.values;
}

FilamentMapMode Print::get_filament_map_mode() const
{
    return m_config.filament_map_mode;
}

std::vector<std::set<int>> Print::get_physical_unprintable_filaments(const std::vector<unsigned int>& used_filaments) const
{
    int extruder_num = m_config.nozzle_diameter.size();
    std::vector<std::set<int>>physical_unprintables(extruder_num);
    if (extruder_num < 2)
        return physical_unprintables;

    // A filament's line widths come from the diameter nozzle_diameter_for_filament() gives it before grouping, so
    // grouping may only move it to a tool with a nozzle of that diameter.
    const std::shared_ptr<const MachineTopology> topology = this->topology();
    const bool assigns_tools  = this->filament_map_assigns_tools();
    const bool keeps_diameter = assigns_tools;
    auto tool_has_diameter = [&](int tool, double diameter) {
        bool listed = false;
        for (const MachineTopology::Nozzle &nozzle : topology->nozzles)
            if (nozzle.tool == tool && nozzle.installed) {
                if (is_approx(nozzle.diameter, diameter))
                    return true;
                listed = true;
            }
        return !listed && is_approx(m_config.nozzle_diameter.get_at(tool), diameter);
    };

    // The tools the objects' positions bar each filament from, which the grouping adds to these limits.
    std::vector<std::set<int>> geometric_unprintables = m_geometric_unprintable_filaments;
    if (has_any_mixed_filament(m_config.filament_is_mixed.values))
        expand_mixed_slots_in_unprintables(geometric_unprintables, m_config.filament_is_mixed.values, m_config.filament_mixed_components.values);
    auto geometrically_barred = [&geometric_unprintables](int tool, unsigned int filament_idx) {
        return size_t(tool) < geometric_unprintables.size() && geometric_unprintables[size_t(tool)].count(int(filament_idx)) != 0;
    };

    // The extruders a filament may not print on; filament_printable may be shorter than the filament count, and
    // get_at() clamps. A filament barred from every extruder keeps its first limit only.
    auto get_unprintable_extruder_ids = [&](unsigned int filament_idx) {
        const int    status   = m_config.filament_printable.get_at(filament_idx);
        const double diameter = keeps_diameter ? nozzle_diameter_for_filament(m_config, int(filament_idx) + 1, assigns_tools) : 0.;
        auto barred_extruders = [&](bool by_diameter) {
            std::vector<int> barred;
            for (int i = 0; i < extruder_num; ++i)
                if (!filament_printable_on_extruder(status, i) || (by_diameter && !tool_has_diameter(i, diameter)))
                    barred.emplace_back(i);
            return barred;
        };
        auto leaves_a_tool = [&](const std::vector<int> &barred) {
            for (int i = 0; i < extruder_num; ++i)
                if (std::find(barred.begin(), barred.end(), i) == barred.end() && !geometrically_barred(i, filament_idx))
                    return true;
            return false;
        };
        std::vector<int> barred = barred_extruders(keeps_diameter);
        // Where the objects' positions bar every tool of the filament's diameter, the diameter limit is dropped if another
        // tool remains, and the filament prints there with the line widths of the diameter it was sliced with.
        if (keeps_diameter && !leaves_a_tool(barred)) {
            std::vector<int> without_diameter = barred_extruders(false);
            if (leaves_a_tool(without_diameter))
                barred = std::move(without_diameter);
        }
        if (barred.size() == size_t(extruder_num))
            barred.resize(1);
        return barred;
    };


    std::set<int> tpu_filaments;
    for (auto f : used_filaments) {
        if (m_config.filament_type.get_at(f) == "TPU")
            tpu_filaments.insert(f);
    }

    for (auto f : used_filaments)
        for (int extruder_id : get_unprintable_extruder_ids(f))
            physical_unprintables[extruder_id].insert(f);

    return physical_unprintables;
}

std::map<int, std::set<NozzleVolumeType>> Print::get_filament_unprintable_flow(const std::vector<unsigned int> &used_filaments) const
{
    return filament_unprintable_flow(m_ori_full_print_config, m_config.printer_extruder_variant.values, used_filaments);
}

std::map<int, std::set<NozzleVolumeType>> filament_unprintable_flow(const ConfigBase                &full_config,
                                                                    const std::vector<std::string> &extruder_variant_list,
                                                                    const std::vector<unsigned int> &used_filaments)
{
    std::map<int, std::set<NozzleVolumeType>> ret;
    // Only printers declaring this dedicated path need its diameter constraint;
    // other printers may use 2.85 mm filament with an ordinary hotend.
    if (get_extruder_supported_nozzle_volume_types(m_full_print_config, 0).count(nvtTPU285))
        for (unsigned int filament : used_filaments) {
            const bool uses_285 = m_config.filament_diameter.get_at(filament) > 2.5;
            for (NozzleVolumeType type : get_valid_nozzle_volume_type())
                if (uses_285 != (type == nvtTPU285)) ret[filament].insert(type);
        }
    std::vector<std::string> extruder_variant_list = m_config.printer_extruder_variant.values;
    // A filament that declares no extruder variants carries no further flow restriction.
    const ConfigOptionStrings *filament_variant_opt = m_ori_full_print_config.option<ConfigOptionStrings>("filament_extruder_variant");
    std::vector<std::string> filament_variant_list = filament_variant_opt ? filament_variant_opt->values : std::vector<std::string>{};
    std::vector<int> filament_self_index;
    if (!full_config.has("filament_self_index"))
        filament_self_index.resize(filament_variant_list.size(), 1);
    else
        filament_self_index = full_config.option<ConfigOptionInts>("filament_self_index")->values;
    std::unordered_set<int> used_fils_set(used_filaments.begin(), used_filaments.end());

    std::unordered_map<int, std::set<NozzleVolumeType>> filament_variant_map;
    // A variant column without an owner entry carries no restriction.
    const size_t column_count = std::min(filament_variant_list.size(), filament_self_index.size());
    for (size_t i = 0; i < column_count; ++i) {
        NozzleVolumeType volume = convert_to_nvt_type(filament_variant_list[i]);
        if(volume != nvtHybrid) filament_variant_map[filament_self_index[i]].push_back(filament_variant_list[i]);
    }

    for (auto iter : filament_variant_map) {
        int fil_idx = iter.first - 1;
        if (used_fils_set.find(fil_idx) == used_fils_set.end()) continue;
        for (int exd_idx = 0; exd_idx < extruder_variant_list.size(); ++exd_idx) {
            auto exd_volume = convert_to_nvt_type(extruder_variant_list[exd_idx]);
            assert(exd_volume != nvtHybrid);
            if (exd_volume != nvtHybrid && !is_nozzle_printable_for_filament(exd_volume, iter.second, true))
                ret[fil_idx].insert(exd_volume);
        }
    }
    const auto *hotend_as_extruder = m_ori_full_print_config.option<ConfigOptionBool>("handle_hotend_as_extruder");
    if (!hotend_as_extruder || !hotend_as_extruder->value)
        return ret;
    const auto *diameters = m_ori_full_print_config.option<ConfigOptionFloats>("filament_diameter");
    for (unsigned int filament : used_filaments) {
        const bool uses_285 = diameters && !diameters->values.empty() && diameters->get_at(filament) > 2.0;
        if (uses_285) {
            for (NozzleVolumeType flow : get_valid_nozzle_volume_type())
                if (flow != nvtTPU285)
                    ret[int(filament)].insert(flow);
        } else {
            ret[int(filament)].insert(nvtTPU285);
        }
    }
    return ret;
}


std::vector<double> Print::get_extruder_printable_height() const
{
    return m_config.extruder_printable_height.values;
}

std::vector<Polygons> Print::get_extruder_printable_polygons() const
{
    std::vector<Polygons>           extruder_printable_polys;
    std::vector<std::vector<Vec2d>> extruder_printable_areas = m_config.extruder_printable_area.values;
    for (const auto &e_printable_area : extruder_printable_areas) {
        Polygons ploys = {Polygon::new_scale(e_printable_area)};
        extruder_printable_polys.emplace_back(ploys);
    }
    return extruder_printable_polys;
}

std::vector<Polygons> Print::get_extruder_unprintable_polygons() const
{
    std::vector<Vec2d>              printable_area           = m_config.printable_area.values;
    Polygon                         printable_poly           = Polygon::new_scale(printable_area);
    std::vector<std::vector<Vec2d>> extruder_printable_areas = m_config.extruder_printable_area.values;
    std::vector<Polygons>           extruder_unprintable_polys;
    for (const auto &e_printable_area : extruder_printable_areas) {
        Polygons ploys = diff(printable_poly, Polygon::new_scale(e_printable_area));
        extruder_unprintable_polys.emplace_back(ploys);
    }
    return extruder_unprintable_polys;
}

size_t Print::get_extruder_id(unsigned int filament_id) const
{
    std::vector<int> filament_map = get_filament_maps();
    if (filament_id < filament_map.size()) {
        return filament_map[filament_id] - 1;
    }
    return 0;
}

// Region reachable by every extruder = intersection of all per-extruder printable areas.
// For single-nozzle printers, or whenever extruder_printable_area is unpopulated / degenerate (all
// current single/dual profiles), fall back to the full printable_area so the wipe-tower-center clamp
// is identical to the previous full-bed clamp.
Polygons Print::get_extruder_shared_printable_polygon() const
{
    const std::vector<Vec2ds>& extruder_printable_areas = m_config.extruder_printable_area.values;
    if (m_config.nozzle_diameter.size() < 2 || extruder_printable_areas.empty())
        return {Polygon::new_scale(m_config.printable_area.values)};
    for (const Vec2ds& area : extruder_printable_areas)
        if (area.size() < 3)
            return {Polygon::new_scale(m_config.printable_area.values)};

    Polygons shared_printable_polys = {Polygon::new_scale(extruder_printable_areas.front())};
    for (size_t i = 1; i < extruder_printable_areas.size(); ++i)
        shared_printable_polys = intersection(shared_printable_polys, Polygons{Polygon::new_scale(extruder_printable_areas[i])});
    return shared_printable_polys;
}

void Print::set_nozzle_group_result(std::shared_ptr<MultiNozzleUtils::NozzleGroupResultBase> result)
{
    m_nozzle_group_result         = std::move(result);
    m_layered_nozzle_group_result = std::dynamic_pointer_cast<MultiNozzleUtils::LayeredNozzleGroupResult>(m_nozzle_group_result);
    // H3C: every rack hotend is its own extruder for flushing and the prime tower.
    if (m_layered_nozzle_group_result)
        m_layered_nozzle_group_result->set_handle_nozzle_as_extruder(m_config.handle_hotend_as_extruder.value);
    ++m_config_index_generation;
}

// Dynamic (per-layer selector) regroup predicate.
// Orca: enable_filament_dynamic_map is a project flag registered in the ConfigDef but NOT a static
// PrintConfig member, so it is read from the applied full config. No profile sets it; it is turned
// on per project by the "smart filament assign" checkbox (shown when a filament track switch is
// ready), so absent-key -> nullptr -> false keeps the static grouping path (identical output) for
// everything else. There is no mixed-colour-filament guard (mixed-colour filaments are not
// supported). The remaining gates (auto-for-flush mode, multi-extruder machine) read the static
// PrintConfig members.
bool Print::is_dynamic_group_reorder() const
{
    const auto *opt     = m_full_print_config.option<ConfigOptionBool>("enable_filament_dynamic_map");
    const bool  enabled = opt && opt->value;
    // The per-layer regroup is written for Bambu's two-extruder printers.
    if (!enabled || !is_BBL_printer() || m_config.filament_map_mode != FilamentMapMode::fmmAutoForFlush ||
        m_config.nozzle_diameter.size() != 2)
        return false;

    // Dynamic regrouping and mixed-color slots are incompatible: a mixed slot is resolved to
    // different physical components per layer, so a group assignment made up-front would be wrong.
    const auto &is_mixed = m_config.filament_is_mixed.values;
    for (unsigned int filament_id : extruders()) {
        if (filament_id < is_mixed.size() && is_mixed[filament_id])
            return false;
    }
    return true;
}

int Print::get_filament_config_indx(int filament_id, int layer_id, bool use_cache)
{
    return get_config_index(filament_id, layer_id, m_config.filament_extruder_variant.values, m_filament_self_index, use_cache ? &m_filament_index_map : nullptr);
}

void Print::update_filament_self_index_cache()
{
    m_missing_nozzle_group_logged.clear();   // reset the per-slice get_config_index log dedupe
    ++m_config_index_generation;

    std::vector<int> values;
    if (m_full_print_config.has("filament_self_index")) {
        values = m_full_print_config.option<ConfigOptionInts>("filament_self_index")->values;
    } else if (m_ori_full_print_config.has("filament_self_index")) {
        values = m_ori_full_print_config.option<ConfigOptionInts>("filament_self_index")->values;
    } else {
        values = m_config.filament_self_index.values;
    }

    size_t expected_size = m_config.filament_extruder_variant.values.size();
    m_filament_self_index.clear();
    if (expected_size == 0) {
        m_filament_index_map.clear();
        m_nozzle_index_map.clear();
        return;
    }
    m_filament_self_index.resize(expected_size, 1);
    if (!values.empty()) {
        for (size_t i = 0; i < expected_size; ++i) {
            int v = i < values.size() ? values[i] : 1;
            if (v <= 0)
                v = 1;
            m_filament_self_index[i] = v;
        }
    }
    m_filament_index_map.clear();
    m_nozzle_index_map.clear();
}

int Print::get_nozzle_config_index(int filament_id, int layer_id)
{
    // Orca: print_extruder_id/print_extruder_variant are PrintRegionConfig members in this codebase;
    // the process-wide expanded values live in the default region config (regions never override them).
    return get_config_index(filament_id, layer_id, m_default_region_config.print_extruder_variant.values, m_default_region_config.print_extruder_id.values, m_nozzle_index_map);
}

int Print::get_config_index(int filament_id, int layer_id, const std::vector<std::string> &variant_list, const std::vector<int>& self_index_list, FilamentIndexMap *index_map)
{
    const MultiNozzleUtils::LayeredNozzleGroupResult *group_result = m_layered_nozzle_group_result.get();
    // Orca: defensive — when no grouping producer has published a result yet, fall back to the
    // static identity: one filament-variant column per filament.
    if (!group_result)
        return filament_id;
    auto nozzle_info  = group_result->get_nozzle_for_filament(filament_id, layer_id);
    if (!nozzle_info.has_value()) {
        // Orca: this fallback runs per-filament/per-layer in the g-code hot path — log once per filament
        // (reset each slice) instead of flooding thousands of identical lines that bury the real error.
        // Without the cache, the log set is left alone too; the cached caller reports the same filament.
        if (index_map && m_missing_nozzle_group_logged.insert(filament_id).second)
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__
                                     << boost::format(", Line %1%: could not found group_nozzle_info corresponding to filament_id %2%, layer_id %3% (further occurrences for this filament suppressed)") % __LINE__ % filament_id %
                                            layer_id;
        return 0;
    }

    ExtruderType     extruder_type      = ExtruderType(m_config.extruder_type.get_at(nozzle_info->extruder_id));
    NozzleVolumeType nozzle_volume_type = nozzle_info->volume_type;
    if (!index_map)
        return get_config_index_base(nozzle_volume_type, extruder_type, filament_id + 1, variant_list, self_index_list);

    FilamentIndexKey key{filament_id, extruder_type, nozzle_volume_type};
    auto             iter = index_map->find(key);
    if (iter == index_map->end()) {
        int index = get_config_index_base(nozzle_volume_type, extruder_type, filament_id + 1, variant_list, self_index_list);
        (*index_map)[key] = index;
        return index;
    } else {
        return iter->second;
    }
}

int Print::get_config_index(int filament_id, int layer_id, const std::vector<std::string> &variant_list, const std::vector<int>& self_index_list, PrintIndexMap &index_map)
{
    const MultiNozzleUtils::LayeredNozzleGroupResult *group_result = m_layered_nozzle_group_result.get();
    // Orca: same static fallback as the filament overload; the slot degenerates to the filament's
    // extruder column (filament_map is 1 based, get_extruder_id guards the filament id range).
    if (!group_result)
        return (int)get_extruder_id(filament_id);
    auto nozzle_info  = group_result->get_nozzle_for_filament(filament_id, layer_id);
    if (!nozzle_info.has_value()) {
        // Orca: this fallback runs per-filament/per-layer in the g-code hot path — log once per filament
        // (reset each slice) instead of flooding thousands of identical lines that bury the real error.
        if (m_missing_nozzle_group_logged.insert(filament_id).second)
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__
                                     << boost::format(", Line %1%: could not found group_nozzle_info corresponding to filament_id %2%, layer_id %3% (further occurrences for this filament suppressed)") % __LINE__ % filament_id %
                                            layer_id;
        return 0;
    }

    int              extruder_id        = nozzle_info->extruder_id + 1; // to 1 based
    ExtruderType     extruder_type      = ExtruderType(m_config.extruder_type.get_at(nozzle_info->extruder_id));
    NozzleVolumeType nozzle_volume_type = nozzle_info->volume_type;

    PrintIndexKey key{filament_id, extruder_id, extruder_type, nozzle_volume_type};
    auto          iter = index_map.find(key);
    if (iter == index_map.end()) {
        int index = get_config_index_base(nozzle_volume_type, extruder_type, extruder_id, variant_list, self_index_list);
        index_map[key] = index;
        return index;
    } else {
        return index_map[key];
    }
}

// Wipe tower support.
bool Print::has_wipe_tower() const
{
    // Belt printers never get the classic wipe tower: its G-code is generated
    // directly in machine XY coordinates and bypasses the belt rotation
    // transform. Purging is routed into the belt purge prism instead
    // (see has_belt_purge_tower() / _plan_belt_purge()).
    if (m_config.belt_printer.value)
        return false;

    if (m_config.enable_prime_tower.value == true) {
        if (m_config.enable_wrapping_detection.value && m_config.wrapping_exclude_area.values.size() > 2)
            return true;

        if (enable_timelapse_print())
            return true;

        return !m_config.spiral_mode.value && m_config.filament_diameter.values.size() > 1;
    }
    return false;
}


bool Print::uses_rack_prime_tower() const
{
    return this->wipe_tower_type() != WipeTowerType::Type2 &&
           (multi_nozzle_diameter_mode_enabled(m_full_print_config) || m_config.handle_hotend_as_extruder.value);
}

const WipeTowerData &Print::wipe_tower_data(size_t filaments_cnt) const
{
    // Until the tower is generated, size it with the estimate the GUI/CLI placement uses, so
    // validation cannot reject a position the clamp just accepted.
    if (is_step_done(psWipeTower) || filaments_cnt == 0)
        return m_wipe_tower_data;

    double max_height   = 0.;
    double layer_height = std::numeric_limits<double>::max();
    for (const PrintObject *object : m_objects) {
        max_height   = std::max(max_height, unscale_(double(object->size().z())));
        layer_height = std::min(layer_height, object->config().layer_height.value);
    }
    if (max_height < EPSILON)
        return m_wipe_tower_data;

    const WipeTowerFootprint footprint = estimate_wipe_tower_footprint(m_config, this->wipe_tower_type(), this->extruders(true), layer_height, max_height);
    WipeTowerData &data = const_cast<Print *>(this)->m_wipe_tower_data;
    data.depth      = float(footprint.depth);
    data.width      = float(footprint.width);
    data.brim_width = float(footprint.brim_width);
    return m_wipe_tower_data;
}

bool Print::enable_timelapse_print() const
{
    return m_config.timelapse_type.value == TimelapseType::tlSmooth;
}


// Multi-diameter mode: a grid layer no nozzle prints on has no filament in the tool ordering and is no layer
// change. The tower may still print there (its foundation, or a slab that ends between two object layers), so
// such a layer gets the filament of the tower extrusions. A layer the planner folded into the slab above has an
// empty result, and a compacted tower skips a sparse layer: both stay without a filament.
static void seed_emitted_tower_layers(WipeTowerData &data, bool sparse_layers_skipped)
{
    std::vector<int> filaments;
    filaments.reserve(data.tool_changes.size());
    for (const std::vector<WipeTower::ToolChangeResult> &layer : data.tool_changes)
        filaments.push_back(layer.empty() || (sparse_layers_skipped && wipe_tower_layer_is_sparse(layer)) ? -1 : layer.front().new_tool);
    data.tool_ordering.seed_tower_layers(filaments);
}

// Ported from Bambu Studio's Print::_make_wipe_tower(). The tool ordering and the virtual support layers are
// prepared by _make_wipe_tower(), which also tells whether the first tower layer prints an object or support of its
// own (foundation_required) as it stood before a virtual support layer was added under the tower.
void Print::_make_multi_diameter_wipe_tower(unsigned int number_of_extruders, bool foundation_required)
{
    auto print_group_result = get_layered_nozzle_group_result();
    const MultiNozzleUtils::LayeredNozzleGroupResult &group_result =
        print_group_result ? *print_group_result : m_wipe_tower_data.tool_ordering.get_layered_nozzle_group_result();

    MultiDiameter::WipeTower wipe_tower(m_config, m_plate_index, m_origin, m_wipe_tower_data.tool_ordering.first_extruder(),
                                        m_wipe_tower_data.tool_ordering.empty() ? 0.f : m_wipe_tower_data.tool_ordering.back().print_z,
                                        m_wipe_tower_data.tool_ordering.all_extruders());
    wipe_tower.set_foundation_required(foundation_required);
    wipe_tower.set_first_layer_flow_ratio(m_default_object_config.set_other_flow_ratios
                                              ? float(m_default_region_config.first_layer_flow_ratio)
                                              : 1.f);
    wipe_tower.set_has_tpu_filament(this->has_tpu_filament());
    wipe_tower.set_multi_diameter_print(this->uses_multiple_nozzle_diameters());
    wipe_tower.set_tower_grid_reference_nozzle(float(layer_grid_nozzle_diameter(m_full_print_config)));
    wipe_tower.set_tower_grid_layer_height(float(m_objects.front()->slicing_parameters().layer_height));
    // A single-diameter print of a rack printer keeps the process values of the tower.
    wipe_tower.set_per_nozzle_tower_params(multi_nozzle_diameter_mode_enabled(m_full_print_config));
    wipe_tower.set_nozzle_group_result(group_result);
    {
        // Orca: acceleration options are object-scope, see _make_wipe_tower().
        std::vector<double> first_layer_travel_accels;
        for (size_t i = 0; i < m_config.initial_layer_travel_acceleration.values.size(); ++i)
            first_layer_travel_accels.emplace_back(m_full_print_config.get_abs_value_at("initial_layer_travel_acceleration", i));
        wipe_tower.set_accelerations(m_default_object_config.default_acceleration.values,
                                     m_default_object_config.initial_layer_acceleration.values,
                                     m_default_object_config.travel_acceleration.values,
                                     first_layer_travel_accels);
    }
    {
        const ConfigOptionBool* hfs = m_full_print_config.option<ConfigOptionBool>("has_filament_switcher");
        wipe_tower.set_has_filament_switcher(hfs && hfs->value);
    }
    wipe_tower.set_shared_print_bed(this->get_extruder_shared_printable_polygon());
    // Set the extruder & material properties at the wipe tower object.
    for (size_t i = 0; i < number_of_extruders; ++ i)
        wipe_tower.set_extruder(i, m_config, size_t(this->get_filament_config_indx(int(i), 0)));
    // As Bambu Studio: a multi-diameter plate printing with one diameter lays the tower with that nozzle's widths.
    if (m_single_diameter_layering_nozzle > EPSILON)
        wipe_tower.set_single_diameter_parameters(float(m_single_diameter_layering_nozzle));

    std::set<int> used_filament_ids;

    // Lets go through the wipe tower layers and determine pairs of extruder changes for each
    // to pass to wipe_tower (so that it can use it for planning the layout of the tower)
    {
        const size_t nozzle_nums = m_config.nozzle_diameter.values.size();
        using FlushMatrix = std::vector<std::vector<float>>;
        std::vector<FlushMatrix> multi_extruder_flush;
        for (size_t nozzle_id = 0; nozzle_id < nozzle_nums; ++nozzle_id) {
            std::vector<float> flush_matrix(cast<float>(get_flush_volumes_matrix(m_config.flush_volumes_matrix.values, nozzle_id, nozzle_nums)));
            std::vector<std::vector<float>> wipe_volumes;
            for (unsigned int i = 0; i < number_of_extruders; ++i)
                wipe_volumes.push_back(std::vector<float>(flush_matrix.begin() + i * number_of_extruders, flush_matrix.begin() + (i + 1) * number_of_extruders));
            multi_extruder_flush.emplace_back(wipe_volumes);
        }

        MultiNozzleUtils::NozzleStatusRecorder nozzle_recorder;
        const std::vector<int> filament_maps = get_filament_maps();
        int layer_idx = -1;

        unsigned int old_filament_id = m_wipe_tower_data.tool_ordering.first_extruder();
        if (auto first_nozzle_info = group_result.get_nozzle_for_filament(old_filament_id, layer_idx))
            nozzle_recorder.set_nozzle_status(first_nozzle_info->group_id, old_filament_id, first_nozzle_info->extruder_id);

        for (auto& layer_tools : m_wipe_tower_data.tool_ordering.layer_tools()) { // for all layers
            ++layer_idx;

            if (!layer_tools.has_wipe_tower) {
                // This layer changes tools directly because it has no wipe-tower visit. Keep the planner's
                // loaded-filament and nozzle state aligned with the G-code writer before the next tower layer.
                for (const unsigned int filament_id : layer_tools.extruders) {
                    auto nozzle_info = group_result.get_nozzle_for_filament(filament_id, layer_idx);
                    if (!nozzle_info)
                        continue;
                    old_filament_id = filament_id;
                    nozzle_recorder.set_nozzle_status(nozzle_info->group_id, filament_id, nozzle_info->extruder_id);
                }
                continue;
            }
            wipe_tower.plan_toolchange((float)layer_tools.print_z, (float)layer_tools.wipe_tower_layer_height, old_filament_id, old_filament_id);

            used_filament_ids.insert(layer_tools.extruders.begin(), layer_tools.extruders.end());

            for (const auto filament_id : layer_tools.extruders) {
                if (filament_id == old_filament_id)
                    continue;

                auto nozzle_info = group_result.get_nozzle_for_filament(filament_id, layer_idx);
                // The filament may not be mapped to any nozzle on this layer.
                if (!nozzle_info)
                    continue;

                const int extruder_id = nozzle_info->extruder_id;
                const int nozzle_id   = nozzle_info->group_id;
                const int prev_nozzle_filament = nozzle_recorder.get_filament_in_nozzle(nozzle_id);

                float volume_to_purge = 0;
                if (!nozzle_recorder.is_nozzle_empty(nozzle_id) && int(filament_id) != prev_nozzle_filament) {
                    volume_to_purge = multi_extruder_flush[extruder_id][prev_nozzle_filament][filament_id];
                    const float multiplier = (m_config.prime_volume_mode == PrimeVolumeMode::pvmFast) ? m_config.flush_multiplier_fast.get_at(extruder_id) :
                                                                                                        m_config.flush_multiplier.get_at(extruder_id);
                    volume_to_purge *= multiplier;
                    volume_to_purge = layer_tools.wiping_extrusions().mark_wiping_extrusions(*this, old_filament_id, filament_id, volume_to_purge);
                }

                // During the filament change, the extruder will extrude an extra length of grab_length for the corresponding detection, so the purge can reduce this length.
                const int   grab_extruder_id  = filament_id < filament_maps.size() ? filament_maps[filament_id] - 1 : extruder_id;
                const float grab_purge_volume = m_config.grab_length.get_at(grab_extruder_id) * 2.4; //(diameter/2)^2*PI=2.4
                volume_to_purge = std::max(0.f, volume_to_purge - grab_purge_volume);

                float wipe_volume_ec = filament_id < m_config.filament_prime_volume.values.size()
                    ? m_config.filament_prime_volume.values[filament_id]
                    : (float) m_config.prime_volume;
                float wipe_volume_nc = filament_id < m_config.filament_prime_volume_nc.values.size()
                    ? m_config.filament_prime_volume_nc.values[filament_id]
                    : (float) m_config.prime_volume;
                if (m_config.prime_volume_mode == PrimeVolumeMode::pvmSaving) {
                    wipe_volume_ec = 15.f;
                    wipe_volume_nc = 15.f;
                }
                wipe_tower.plan_toolchange((float)layer_tools.print_z, (float)layer_tools.wipe_tower_layer_height, old_filament_id, filament_id,
                                           wipe_volume_ec, wipe_volume_nc, volume_to_purge);
                old_filament_id = filament_id;

                nozzle_recorder.set_nozzle_status(nozzle_id, filament_id, extruder_id);
            }
            layer_tools.wiping_extrusions().ensure_perimeters_infills_order(*this);

            // if enable timelapse, slice all layer
            if (m_config.enable_wrapping_detection || enable_timelapse_print()) {
                if (layer_tools.wipe_tower_partitions == 0) wipe_tower.set_last_layer_extruder_fill(false);
                continue;
            }

            if (&layer_tools == &m_wipe_tower_data.tool_ordering.back() || (&layer_tools + 1)->wipe_tower_partitions == 0)
                break;
        }
    }
    wipe_tower.set_used_filament_ids(std::vector<int>(used_filament_ids.begin(), used_filament_ids.end()));

    std::vector<int> categories;
    for (size_t i = 0; i < m_config.filament_adhesiveness_category.values.size(); ++i)
        categories.push_back(m_config.filament_adhesiveness_category.get_at(i));
    wipe_tower.set_filament_categories(categories);

    // Generate the wipe tower layers.
    std::vector<std::vector<MultiDiameter::WipeTower::ToolChangeResult>> tool_changes;
    tool_changes.reserve(m_wipe_tower_data.tool_ordering.layer_tools().size());
    wipe_tower.generate_new(tool_changes);
    m_wipe_tower_data.tool_changes.reserve(tool_changes.size());
    for (const auto &layer : tool_changes) {
        m_wipe_tower_data.tool_changes.emplace_back();
        m_wipe_tower_data.tool_changes.back().reserve(layer.size());
        for (const auto &result : layer)
            m_wipe_tower_data.tool_changes.back().emplace_back(MultiDiameter::to_tool_change_result(result));
    }
    seed_emitted_tower_layers(m_wipe_tower_data, wipe_tower_sparse_layers_skipped(m_config));
    // generate_new() keeps an empty slot per planned layer for G-code indexing. A tower with no content at all
    // must still leave tool_changes empty, which consumers read as "no wipe tower was generated".
    if (std::all_of(m_wipe_tower_data.tool_changes.begin(), m_wipe_tower_data.tool_changes.end(),
                    [](const std::vector<WipeTower::ToolChangeResult> &layer) { return layer.empty(); }))
        m_wipe_tower_data.tool_changes.clear();
    m_wipe_tower_data.depth      = wipe_tower.get_depth();
    m_wipe_tower_data.width      = wipe_tower.width();
    m_wipe_tower_data.brim_width = wipe_tower.get_brim_width();
    m_wipe_tower_data.bbx        = wipe_tower.get_bbx();
    m_wipe_tower_data.rib_offset = wipe_tower.get_rib_offset();

    // Unload the current filament over the purge tower. Direct single-diameter layering unloads at the sliced layer
    // height: the nozzle may be coarser or finer than the process preset.
    const coordf_t layer_height = m_single_diameter_layering_nozzle > EPSILON ?
        m_objects.front()->slicing_parameters().layer_height : m_objects.front()->config().layer_height.value;
    bool generate_final_purge = true;
    if (m_wipe_tower_data.tool_ordering.back().wipe_tower_partitions > 0) {
        // The wipe tower goes up to the last layer of the print.
        if (wipe_tower.layer_finished())
            // The wipe tower is printed to the top of the print and it has no space left for the final extruder purge.
            // Lift Z to the next layer.
            wipe_tower.set_layer(float(m_wipe_tower_data.tool_ordering.back().print_z + layer_height), float(layer_height), 0, false, true);
    } else {
        // The wipe tower does not reach the last print layer. Skip the final purge as _make_wipe_tower() does.
        generate_final_purge = false;
    }
    m_wipe_tower_data.final_purge = generate_final_purge
        ? Slic3r::make_unique<WipeTower::ToolChangeResult>(MultiDiameter::to_tool_change_result(wipe_tower.tool_change((unsigned int)(-1))))
        : Slic3r::make_unique<WipeTower::ToolChangeResult>();

    m_wipe_tower_data.used_filament         = wipe_tower.get_used_filament();
    m_wipe_tower_data.number_of_toolchanges = wipe_tower.get_number_of_toolchanges();
    m_wipe_tower_data.construct_mesh(wipe_tower.width(), wipe_tower.get_depth(), wipe_tower.get_height(), wipe_tower.get_brim_width(), config().wipe_tower_wall_type.value == WipeTowerWallType::wtwRib,
                                     wipe_tower.get_rib_width(), wipe_tower.get_rib_length(), config().wipe_tower_fillet_wall.value);
    const Vec3d origin           = this->get_plate_origin();
    m_fake_wipe_tower.rib_offset = wipe_tower.get_rib_offset();
    m_fake_wipe_tower.set_fake_extrusion_data(wipe_tower.position() + m_fake_wipe_tower.rib_offset, wipe_tower.width(), wipe_tower.get_height(), wipe_tower.get_layer_height(),
                                              m_wipe_tower_data.depth,
                                              m_wipe_tower_data.brim_width, {scale_(origin.x()), scale_(origin.y())});
    m_fake_wipe_tower.outer_wall = wipe_tower.get_outer_wall();
}

void Print::_make_wipe_tower()
{
    m_wipe_tower_data.clear();

    // BBS
    const unsigned int number_of_extruders = (unsigned int)(m_config.filament_colour.values.size());

    const bool is_wipe_tower_type2 = this->wipe_tower_type() == WipeTowerType::Type2;
    // Let the ToolOrdering class know there will be initial priming extrusions at the start of the print.
    m_wipe_tower_data.tool_ordering = ToolOrdering(*this, (unsigned int) -1, is_wipe_tower_type2);
    m_wipe_tower_data.tool_ordering.sort_and_build_data(*this, (unsigned int)-1, is_wipe_tower_type2);

    if (!m_wipe_tower_data.tool_ordering.has_wipe_tower())
        // Don't generate any wipe tower.
        return;

    // Orca: validate() leaves the layering unchecked when only the support could change filaments, since
    // it cannot know before slicing whether there is any support. Now that there are tool changes, check it.
    if (! this->wipe_tower_certain_before_slicing())
        if (StringObjectException error = this->validate_wipe_tower_layering(); ! error.string.empty())
            throw Slic3r::SlicingError(error.string, error.object ? error.object->id().id : 0);

    // As Bambu Studio: whether the first layer prints an object or support of its own, read before the loop below marks
    // every tower-only layer as printing (virtual) support. A tower-only first layer of the multi-diameter grid is then
    // handed to the tool change above it instead of being printed as a foundation of its own.
    const bool foundation_required =
        !m_wipe_tower_data.tool_ordering.empty() &&
        (m_wipe_tower_data.tool_ordering.front().has_object ||
         m_wipe_tower_data.tool_ordering.front().has_support);

    // Check whether there are any layers in m_tool_ordering, which are marked with has_wipe_tower,
    // they print neither object, nor support. Each such layer needs a virtual support layer
    // counterpart in m_objects.front() so that GCode::collect_layers_to_print picks it up and the
    // wipe tower G-code is actually emitted for that z. Such layers appear in two scenarios:
    //   - above the raft, between raft top and the first real object layer
    //     (see https://github.com/prusa3d/PrusaSlicer/issues/607);
    //   - between two real wipe-tower layers, when one object is fully floating above another and
    //     the support_top_z_distance / support_bottom_z_distance gap leaves interior z values with
    //     neither object nor support (continuity fill in ToolOrdering::fill_wipe_tower_partitions).
    // The previous implementation only handled the first contiguous run starting at the first
    // virtual layer, which made the second scenario silently produce empty wipe-tower layers.
    {
        auto &support_layers = m_objects.front()->support_layers();
        auto it_layer = support_layers.begin();
        const size_t idx_end = m_wipe_tower_data.tool_ordering.layer_tools().size();
        for (size_t i = 0; i < idx_end; ++ i) {
            LayerTools &lt = const_cast<LayerTools&>(m_wipe_tower_data.tool_ordering.layer_tools()[i]);
            if (! (lt.has_wipe_tower && ! lt.has_object && ! lt.has_support))
                continue;
            while (it_layer != support_layers.end() && (*it_layer)->print_z + EPSILON < lt.print_z)
                ++ it_layer;
            if (it_layer != support_layers.end() && std::abs((*it_layer)->print_z - lt.print_z) < EPSILON) {
                lt.has_support = true;
                ++ it_layer;
                continue;
            }
            lt.has_support = true;
            double height = lt.print_z - (i == 0 ? 0. : m_wipe_tower_data.tool_ordering.layer_tools()[i-1].print_z);
            //FIXME the support layer ID is set to -1, as Vojtech hopes it is not being used anyway.
            it_layer = m_objects.front()->insert_support_layer(it_layer, -1, 0, height, lt.print_z, lt.print_z - 0.5 * height);
            ++ it_layer;
        }
    }
    this->throw_if_canceled();

    if (this->uses_rack_prime_tower()) {
        this->_make_multi_diameter_wipe_tower(number_of_extruders, foundation_required);
        return;
    }

    if (!is_wipe_tower_type2) {
        // in BBL machine, wipe tower is only use to prime extruder. So just use a global wipe volume.
        WipeTower wipe_tower(m_config, m_plate_index, m_origin, m_wipe_tower_data.tool_ordering.first_extruder(),
                             m_wipe_tower_data.tool_ordering.empty() ? 0.f : m_wipe_tower_data.tool_ordering.back().print_z, m_wipe_tower_data.tool_ordering.all_extruders(),
                             is_BBL_printer());
        // Orca: the tower's first-layer flow follows the user's first-layer flow ratio (BBS reads
        // its initial_layer_flow_ratio here — STUDIO-14254; first_layer_flow_ratio is Orca's analog,
        // default 1.0 in both). Honor the set_other_flow_ratios gate that governs the option
        // everywhere else.
        wipe_tower.set_first_layer_flow_ratio(m_default_object_config.set_other_flow_ratios
                                                  ? float(m_default_region_config.first_layer_flow_ratio)
                                                  : 1.f);
        wipe_tower.set_has_tpu_filament(this->has_tpu_filament());
        // The tower's first layer needs a foundation only when something else prints on the first layer.
        wipe_tower.set_foundation_required(!m_wipe_tower_data.tool_ordering.empty() &&
                                           (m_wipe_tower_data.tool_ordering.front().has_object ||
                                            m_wipe_tower_data.tool_ordering.front().has_support));
        // Per-layer filament->nozzle grouping. sort_and_build_data() above publishes it on the Print
        // for by-layer prints; by-object prints publish only later (psSkirtBrim), so fall back to the
        // ToolOrdering's own copy there. set_extruder() below dereferences it, so it must be set first.
        auto print_group_result = get_layered_nozzle_group_result();
        const MultiNozzleUtils::LayeredNozzleGroupResult &nozzle_group_result =
            print_group_result ? *print_group_result : m_wipe_tower_data.tool_ordering.get_layered_nozzle_group_result();
        wipe_tower.set_nozzle_group_result(nozzle_group_result);
        {
            // Orca: acceleration options are object-scope (PrintConfig members in BBS), so resolve
            // the per-variant columns here; initial_layer_travel_acceleration is FloatOrPercent
            // over travel_acceleration and needs the full config to resolve.
            std::vector<double> first_layer_travel_accels;
            for (size_t i = 0; i < m_config.initial_layer_travel_acceleration.values.size(); ++i)
                first_layer_travel_accels.emplace_back(m_full_print_config.get_abs_value_at("initial_layer_travel_acceleration", i));
            wipe_tower.set_accelerations(m_default_object_config.default_acceleration.values,
                                         m_default_object_config.initial_layer_acceleration.values,
                                         m_default_object_config.travel_acceleration.values,
                                         first_layer_travel_accels);
        }
        // Feed the has_filament_switcher device flag (develop-only dynamic key, read defensively from
        // the full config — no shipping profile sets it) and the shared printable bed used by the PETG
        // pre-extrusion offset clamp. Both are inert unless has_filament_switcher is set.
        {
            const ConfigOptionBool* hfs = m_full_print_config.option<ConfigOptionBool>("has_filament_switcher");
            wipe_tower.set_has_filament_switcher(hfs && hfs->value);
        }
        wipe_tower.set_shared_print_bed(this->get_extruder_shared_printable_polygon());
        // Set the extruder & material properties at the wipe tower object.
        for (size_t i = 0; i < number_of_extruders; ++i)
            wipe_tower.set_extruder(i, m_config, i);

        // BBS: remove priming logic
        // m_wipe_tower_data.priming = Slic3r::make_unique<std::vector<WipeTower::ToolChangeResult>>(
        //    wipe_tower.prime((float)this->skirt_first_layer_height(), m_wipe_tower_data.tool_ordering.all_extruders(), false));

        std::set<int> used_filament_ids;

        // Lets go through the wipe tower layers and determine pairs of extruder changes for each
        // to pass to wipe_tower (so that it can use it for planning the layout of the tower)
        {
        // Get wiping matrix to get number of extruders and convert vector<double> to vector<float>:
        bool               is_mutli_extruder = m_config.nozzle_diameter.values.size() > 1;
        size_t nozzle_nums = m_config.nozzle_diameter.values.size();
        using FlushMatrix = std::vector<std::vector<float>>;
        std::vector<FlushMatrix> multi_extruder_flush;
        for (size_t nozzle_id = 0; nozzle_id < nozzle_nums; ++nozzle_id) {
            std::vector<float> flush_matrix(cast<float>(get_flush_volumes_matrix(m_config.flush_volumes_matrix.values, nozzle_id, nozzle_nums)));
            std::vector<std::vector<float>> wipe_volumes;
            for (unsigned int i = 0; i < number_of_extruders; ++i)
                wipe_volumes.push_back(std::vector<float>(flush_matrix.begin() + i * number_of_extruders, flush_matrix.begin() + (i + 1) * number_of_extruders));

            multi_extruder_flush.emplace_back(wipe_volumes);
        }

        // Per-carousel-slot purge tracking via NozzleStatusRecorder (BBS pattern); the layered
        // group result set on the tower above resolves each filament to its nozzle slot per layer.
        MultiNozzleUtils::NozzleStatusRecorder nozzle_recorder;

        std::vector<int>filament_maps = get_filament_maps();
        int layer_idx = -1;

        unsigned int current_filament_id = m_wipe_tower_data.tool_ordering.first_extruder();
        // Initialize NozzleStatusRecorder with the first filament's carousel slot
        {
            auto nozzle = nozzle_group_result.get_nozzle_for_filament(current_filament_id, layer_idx);
            if (nozzle)
                nozzle_recorder.set_nozzle_status(nozzle->group_id, current_filament_id, nozzle->extruder_id);
        }

        for (auto& layer_tools : m_wipe_tower_data.tool_ordering.layer_tools()) { // for all layers
            ++layer_idx;

            if (!layer_tools.has_wipe_tower) continue;
            bool first_layer = &layer_tools == &m_wipe_tower_data.tool_ordering.front();
            wipe_tower.plan_toolchange((float)layer_tools.wipe_tower_print_z, (float)layer_tools.wipe_tower_layer_height, current_filament_id, current_filament_id);

            used_filament_ids.insert(layer_tools.extruders.begin(), layer_tools.extruders.end());

            for (const auto filament_id : layer_tools.extruders) {
                if (filament_id == current_filament_id)
                    continue;

                float volume_to_purge = 0;

                // Per-carousel-slot purge tracking via NozzleStatusRecorder
                {
                    auto nozzle_info = nozzle_group_result.get_nozzle_for_filament(filament_id, layer_idx);
                    if (nozzle_info) {
                        int extruder_id = nozzle_info->extruder_id;
                        int nozzle_id   = nozzle_info->group_id;
                        int prev_nozzle_filament = nozzle_recorder.get_filament_in_nozzle(nozzle_id);

                        if (!nozzle_recorder.is_nozzle_empty(nozzle_id) &&
                            static_cast<int>(filament_id) != prev_nozzle_filament) {
                            volume_to_purge = multi_extruder_flush[extruder_id][prev_nozzle_filament][filament_id];
                            // Fast purge mode uses flush_multiplier_fast; Default is inert.
                            float flush_multiplier = (m_config.prime_volume_mode == PrimeVolumeMode::pvmFast)
                                ? m_config.flush_multiplier_fast.get_at(extruder_id)
                                : m_config.flush_multiplier.get_at(extruder_id);
                            volume_to_purge *= flush_multiplier;
                            volume_to_purge = layer_tools.wiping_extrusions().mark_wiping_extrusions(
                                *this, current_filament_id, filament_id, volume_to_purge);
                        }
                        nozzle_recorder.set_nozzle_status(nozzle_id, filament_id, extruder_id);
                    }
                }

                //During the filament change, the extruder will extrude an extra length of grab_length for the corresponding detection, so the purge can reduce this length.
                int grab_extruder_id = filament_maps[filament_id] - 1;
                float grab_purge_volume = m_config.grab_length.get_at(grab_extruder_id) * 2.4; //(diameter/2)^2*PI=2.4
                volume_to_purge = std::max(0.f, volume_to_purge - grab_purge_volume);

                // Prime volume per-filament: the tower now picks extruder-change vs nozzle-change
                // (carousel) internally per plan layer, so pass both candidates (BBS pattern).
                float wipe_volume_ec = filament_id < m_config.filament_prime_volume.values.size()
                    ? m_config.filament_prime_volume.values[filament_id]
                    : (float) m_config.prime_volume;
                float wipe_volume_nc = filament_id < m_config.filament_prime_volume_nc.values.size()
                    ? m_config.filament_prime_volume_nc.values[filament_id]
                    : (float) m_config.prime_volume;
                if (m_config.prime_volume_mode == PrimeVolumeMode::pvmSaving) {
                    wipe_volume_ec = 15.f;
                    wipe_volume_nc = 15.f;
                }

                wipe_tower.plan_toolchange((float)layer_tools.wipe_tower_print_z, (float)layer_tools.wipe_tower_layer_height, current_filament_id, filament_id,
                    wipe_volume_ec, wipe_volume_nc, volume_to_purge);
                current_filament_id = filament_id;
            }
            layer_tools.wiping_extrusions().ensure_perimeters_infills_order(*this);

            // if enable timelapse, slice all layer
            if (m_config.enable_wrapping_detection || enable_timelapse_print()) {
                if (layer_tools.wipe_tower_partitions == 0) wipe_tower.set_last_layer_extruder_fill(false);
                continue;
            }

            if (&layer_tools == &m_wipe_tower_data.tool_ordering.back() || (&layer_tools + 1)->wipe_tower_partitions == 0)
                break;
        }
        }

        wipe_tower.set_used_filament_ids(std::vector<int>(used_filament_ids.begin(), used_filament_ids.end()));

        std::vector<int> categories;
        for (size_t i = 0; i < m_config.filament_adhesiveness_category.values.size(); ++i) {
            categories.push_back(m_config.filament_adhesiveness_category.get_at(i));
        }
        wipe_tower.set_filament_categories(categories);

        // Generate the wipe tower layers.
        m_wipe_tower_data.tool_changes.reserve(m_wipe_tower_data.tool_ordering.layer_tools().size());
        wipe_tower.generate_new(m_wipe_tower_data.tool_changes);
        m_wipe_tower_data.depth      = wipe_tower.get_depth();
        m_wipe_tower_data.width      = wipe_tower.width();
        m_wipe_tower_data.brim_width = wipe_tower.get_brim_width();
        m_wipe_tower_data.bbx = wipe_tower.get_bbx();
        m_wipe_tower_data.rib_offset = wipe_tower.get_rib_offset();

        // Unload the current filament over the purge tower.
        coordf_t layer_height = m_objects.front()->config().layer_height.value;
        bool generate_final_purge = true;
        if (m_wipe_tower_data.tool_ordering.back().wipe_tower_partitions > 0) {
            // The wipe tower goes up to the last layer of the print.
            if (wipe_tower.layer_finished()) {
                // The wipe tower is printed to the top of the print and it has no space left for the final extruder purge.
                // Lift Z to the next layer.
                wipe_tower.set_layer(float(m_wipe_tower_data.tool_ordering.back().print_z + layer_height), float(layer_height), 0, false,
                                     true);
            } else {
                // There is yet enough space at this layer of the wipe tower for the final purge.
            }
        } else {
            // The wipe tower does not reach the last print layer.
            // Skip final purge to avoid generating purge lines in mid-air.
            assert(m_wipe_tower_data.tool_ordering.back().wipe_tower_partitions == 0);
            generate_final_purge = false;
        }
        m_wipe_tower_data.final_purge = generate_final_purge
            ? Slic3r::make_unique<WipeTower::ToolChangeResult>(wipe_tower.tool_change((unsigned int)(-1)))
            : Slic3r::make_unique<WipeTower::ToolChangeResult>();

        m_wipe_tower_data.used_filament         = wipe_tower.get_used_filament();
        m_wipe_tower_data.number_of_toolchanges = wipe_tower.get_number_of_toolchanges();
        m_wipe_tower_data.construct_mesh(wipe_tower.width(), wipe_tower.get_depth(), wipe_tower.get_height(), wipe_tower.get_brim_width(), config().wipe_tower_wall_type.value == WipeTowerWallType::wtwRib,
                                         wipe_tower.get_rib_width(), wipe_tower.get_rib_length(), config().wipe_tower_fillet_wall.value);
        const Vec3d origin                      = this->get_plate_origin();
        m_fake_wipe_tower.rib_offset = wipe_tower.get_rib_offset();
        m_fake_wipe_tower.set_fake_extrusion_data(wipe_tower.position() + m_fake_wipe_tower.rib_offset, wipe_tower.width(), wipe_tower.get_height(), wipe_tower.get_layer_height(),
                                                  m_wipe_tower_data.depth,
                                                  m_wipe_tower_data.brim_width, {scale_(origin.x()), scale_(origin.y())});
        m_fake_wipe_tower.outer_wall = wipe_tower.get_outer_wall();
    } else {
        // Get wiping matrix to get number of extruders and convert vector<double> to vector<float>:
        std::vector<float> flush_matrix(cast<float>(m_config.flush_volumes_matrix.values));
        // Extract purging volumes for each extruder pair:
        std::vector<std::vector<float>> wipe_volumes;
        for (unsigned int i = 0; i<number_of_extruders; ++i)
            wipe_volumes.push_back(std::vector<float>(flush_matrix.begin()+i*number_of_extruders, flush_matrix.begin()+(i+1)*number_of_extruders));

        // Orca: itertate over wipe_volumes and change the non-zero values to the prime_volume
        if ((!m_config.purge_in_prime_tower || !m_config.single_extruder_multi_material) && is_wipe_tower_type2) {
            for (unsigned int i = 0; i < number_of_extruders; ++i) {
                for (unsigned int j = 0; j < number_of_extruders; ++j) {
                    if (wipe_volumes[i][j] > 0) {
                        wipe_volumes[i][j] = m_config.prime_volume;
                    }
                }
            }
        }
        // Initialize the wipe tower.
        WipeTower2 wipe_tower(m_config, m_default_region_config, m_plate_index, m_origin, wipe_volumes,
                              m_wipe_tower_data.tool_ordering.first_extruder(), is_BBL_printer());

        // wipe_tower.set_retract();
        // wipe_tower.set_zhop();

        // Set the extruder & material properties at the wipe tower object.
        for (size_t i = 0; i < number_of_extruders; ++i)
            wipe_tower.set_extruder(i, m_config, m_default_object_config.layer_height.value);

        m_wipe_tower_data.priming = Slic3r::make_unique<std::vector<WipeTower::ToolChangeResult>>(
            wipe_tower.prime((float)this->skirt_first_layer_height(), m_wipe_tower_data.tool_ordering.all_extruders(), false));

        // Lets go through the wipe tower layers and determine pairs of extruder changes for each
        // to pass to wipe_tower (so that it can use it for planning the layout of the tower)
        {
            unsigned int current_extruder_id = m_wipe_tower_data.tool_ordering.all_extruders().back();
            for (auto &layer_tools : m_wipe_tower_data.tool_ordering.layer_tools()) { // for all layers
                if (!layer_tools.has_wipe_tower)
                    continue;
                bool first_layer = &layer_tools == &m_wipe_tower_data.tool_ordering.front();
                wipe_tower.plan_toolchange((float) layer_tools.wipe_tower_print_z, (float) layer_tools.wipe_tower_layer_height, current_extruder_id,
                                           current_extruder_id, false);
                for (const auto extruder_id : layer_tools.extruders) {
                    if ((first_layer && extruder_id == m_wipe_tower_data.tool_ordering.all_extruders().back()) || extruder_id !=
                        current_extruder_id) {
                        const bool foundation = std::find(layer_tools.foundation_tools.begin(), layer_tools.foundation_tools.end(),
                                                          extruder_id) != layer_tools.foundation_tools.end();
                        float volume_to_wipe = foundation ? 0.f : m_config.prime_volume.value;
                        if (m_config.purge_in_prime_tower && m_config.single_extruder_multi_material) {
                            volume_to_wipe = wipe_volumes[current_extruder_id][extruder_id]; // total volume to wipe after this toolchange
                            volume_to_wipe *= m_config.flush_multiplier.get_at(0);
                            // Not all of that can be used for infill purging:
                            volume_to_wipe -= (float) m_config.filament_minimal_purge_on_wipe_tower.get_at(extruder_id);

                            // try to assign some infills/objects for the wiping:
                            volume_to_wipe = layer_tools.wiping_extrusions().mark_wiping_extrusions(*this, current_extruder_id, extruder_id,
                                                                                                    volume_to_wipe);

                            // add back the minimal amount toforce on the wipe tower:
                            volume_to_wipe += (float) m_config.filament_minimal_purge_on_wipe_tower.get_at(extruder_id);
                        }

                        // request a toolchange at the wipe tower with at least volume_to_wipe purging amount
                        wipe_tower.plan_toolchange((float) layer_tools.wipe_tower_print_z, (float) layer_tools.wipe_tower_layer_height,
                                                   current_extruder_id, extruder_id, volume_to_wipe);
                        current_extruder_id = extruder_id;
                    }
                }
                layer_tools.wiping_extrusions().ensure_perimeters_infills_order(*this);
                if (&layer_tools == &m_wipe_tower_data.tool_ordering.back() || (&layer_tools + 1)->wipe_tower_partitions == 0)
                    break;
            }
        }

        // Generate the wipe tower layers.
        m_wipe_tower_data.tool_changes.reserve(m_wipe_tower_data.tool_ordering.layer_tools().size());
        wipe_tower.generate(m_wipe_tower_data.tool_changes);
        m_wipe_tower_data.depth             = wipe_tower.get_depth();
        m_wipe_tower_data.width             = wipe_tower.width();
        m_wipe_tower_data.z_and_depth_pairs = wipe_tower.get_z_and_depth_pairs();
        m_wipe_tower_data.brim_width        = wipe_tower.get_brim_width();
        m_wipe_tower_data.height            = wipe_tower.get_wipe_tower_height();
        m_wipe_tower_data.bbx               = wipe_tower.get_bbx();
        m_wipe_tower_data.rib_offset        = wipe_tower.get_rib_offset();

        // Unload the current filament over the purge tower.
        coordf_t layer_height = m_objects.front()->config().layer_height.value;
        const bool independent_columns = wipe_tower.has_independent_tool_layers();
        bool generate_final_purge = true;
        if (!independent_columns && m_wipe_tower_data.tool_ordering.back().wipe_tower_partitions > 0) {
            // The wipe tower goes up to the last layer of the print.
            if (wipe_tower.layer_finished()) {
                // The wipe tower is printed to the top of the print and it has no space left for the final extruder purge.
                // Lift Z to the next layer.
                wipe_tower.set_layer(float(m_wipe_tower_data.tool_ordering.back().print_z + layer_height), float(layer_height), 0, false,
                                     true);
            } else {
                // There is yet enough space at this layer of the wipe tower for the final purge.
            }
        } else if (!independent_columns && m_config.single_extruder_multi_material) {
            // The tower stops below the last print layer, but a single-extruder MMU still has to unload the last
            // filament. Unload at the object's top layer so the nozzle doesn't descend into the part on its way
            // to the tower.
            wipe_tower.set_layer(float(m_wipe_tower_data.tool_ordering.back().print_z), float(layer_height), 0, false, true);
        } else {
            // The wipe tower does not reach the last print layer and nothing needs unloading: without SEMM the
            // final purge only rams, with no retraction or parking, so it would just extrude in mid-air.
            // Skip final purge to avoid generating purge lines in mid-air.
            generate_final_purge = false;
        }
        m_wipe_tower_data.final_purge = generate_final_purge
            ? Slic3r::make_unique<WipeTower::ToolChangeResult>(wipe_tower.tool_change((unsigned int)(-1)))
            : Slic3r::make_unique<WipeTower::ToolChangeResult>();

        m_wipe_tower_data.used_filament         = wipe_tower.get_used_filament();
        m_wipe_tower_data.number_of_toolchanges = wipe_tower.get_number_of_toolchanges();
        // Only a cone wall prints the stabilization cone, whatever cone angle the config holds.
        const float cone_angle = config().wipe_tower_wall_type.value == WipeTowerWallType::wtwCone ?
                                     static_cast<float>(config().wipe_tower_cone_angle.value) : 0.f;
        m_wipe_tower_data.construct_mesh(wipe_tower.width(), wipe_tower.get_depth(),
                                         wipe_tower.get_wipe_tower_height(), wipe_tower.get_brim_width(),
                                         config().wipe_tower_wall_type.value == WipeTowerWallType::wtwRib,
                                         wipe_tower.get_rib_width(), wipe_tower.get_rib_length(),
                                         config().wipe_tower_fillet_wall.value, cone_angle);
        const Vec3d origin                      = this->get_plate_origin();
        // FakeWipeTower::pos is a bed-frame translation applied after rotation
        // (getFakeExtrusionPathsFromWipeTower2 rotates about the local origin), so the
        // tower-local rib offset must be rotated into the bed frame first.
        m_fake_wipe_tower.rib_offset = Eigen::Rotation2Df(Geometry::deg2rad((float)config().wipe_tower_rotation_angle.value)) *
                                       wipe_tower.get_rib_offset();
        m_fake_wipe_tower.set_fake_extrusion_data(wipe_tower.position() + m_fake_wipe_tower.rib_offset, wipe_tower.width(), wipe_tower.get_wipe_tower_height(),
                                                  config().initial_layer_print_height, m_wipe_tower_data.depth,
                                                  m_wipe_tower_data.z_and_depth_pairs, m_wipe_tower_data.brim_width,
                                                  config().wipe_tower_rotation_angle, cone_angle,
                                                  {scale_(origin.x()), scale_(origin.y())});
    }

    // The clamps and checks above work from estimates; re-test the exact generated footprint
    // so an off-plate tower fails with a clear error instead of exporting unprintable G-code
    // (validate() only sees the mesh on its next run).
    if (m_wipe_tower_data.wipe_tower_mesh_data) {
        Polygon footprint = m_wipe_tower_data.wipe_tower_mesh_data->bottom; // includes brim and rib offset
        footprint.rotate(Geometry::deg2rad(m_config.wipe_tower_rotation_angle.value));
        footprint.translate(Point(scale_(m_config.wipe_tower_x.get_at(m_plate_index)),
                                  scale_(m_config.wipe_tower_y.get_at(m_plate_index))));
        const Polygons printable_polys = this->get_extruder_shared_printable_polygon();
        if (!printable_polys.empty() && !diff(Polygons{footprint}, printable_polys).empty()) {
            const BoundingBox fp = get_extents(footprint);
            const BoundingBox pr = get_extents(printable_polys);
            BOOST_LOG_TRIVIAL(error) << boost::format("wipe tower footprint [%1%,%2%]-[%3%,%4%] leaves printable [%5%,%6%]-[%7%,%8%]") %
                unscaled(fp.min.x()) % unscaled(fp.min.y()) % unscaled(fp.max.x()) % unscaled(fp.max.y()) %
                unscaled(pr.min.x()) % unscaled(pr.min.y()) % unscaled(pr.max.x()) % unscaled(pr.max.y());
            throw Slic3r::SlicingError(L("Prime tower is partially outside the printable area, and it cannot be printed.\n"));
        }
        // The cutter/purge corner is a physical obstacle — the brim must stay out like the body.
        if (!intersection(get_bed_excluded_area(m_config), Polygons{footprint}).empty())
            throw Slic3r::SlicingError(L("Prime tower is too close to an exclusion area, and collisions will be caused.\n"));
    }

    // A layer that also prints the prime tower is not spiralized, so a spiral vase height range
    // loses its spiral on these layers. Without sparse layers the tower is printed on the layers
    // with a filament change only.
    if (! m_config.spiral_mode.value && ! m_config.wipe_tower_no_sparse_layers.value && this->has_spiral_mode()) {
        std::vector<float> tower_zs;
        for (const std::vector<WipeTower::ToolChangeResult> &layer_changes : m_wipe_tower_data.tool_changes)
            for (const WipeTower::ToolChangeResult &change : layer_changes)
                if (! change.gcode.empty())
                    tower_zs.emplace_back(change.print_z);
        for (const PrintObject *object : m_objects) {
            const bool affected = std::any_of(object->layers().begin(), object->layers().end(), [&tower_zs](const Layer *layer) {
                return layer->any_spiral_vase_active() &&
                       std::any_of(tower_zs.begin(), tower_zs.end(), [layer](float z) { return std::abs(z - layer->print_z) < EPSILON; });
            });
            if (affected)
                this->active_step_add_warning(
                    PrintStateBase::WarningLevel::NON_CRITICAL,
                    // TRN %1% is the object name.
                    Slic3r::format(_u8L("The prime tower is printed at the height of a spiral vase height range of the object %1%. "
                                        "These layers will not print as a continuous spiral."),
                                   object->model_object()->name));
        }
    }
}

// Generate a recommended G-code output file name based on the format template, default extension, and template parameters
// (timestamps, object placeholders derived from the model, current placeholder prameters and print statistics.
// Use the final print statistics if available, or just keep the print statistics placeholders if not available yet (before G-code is finalized).
std::string Print::output_filename(const std::string &filename_base) const
{
    // Set the placeholders for the data know first after the G-code export is finished.
    // These values will be just propagated into the output file name.
    DynamicConfig config = this->finished() ? this->print_statistics().config() : this->print_statistics().placeholders();
    config.set_key_value("num_filaments", new ConfigOptionInt((int)m_config.nozzle_diameter.size()));
    config.set_key_value("num_extruders", new ConfigOptionInt((int) m_config.nozzle_diameter.size()));
    config.set_key_value("plate_name", new ConfigOptionString(get_plate_name()));
    config.set_key_value("plate_number", new ConfigOptionString(get_plate_number_formatted()));
    config.set_key_value("model_name", new ConfigOptionString(get_model_name()));

    // the same type of filament contains multiple names, support exporting according to the filament name
    auto full_print_config = this->full_print_config();
    const ConfigOptionStrings* filament_settings_id = full_print_config.option<ConfigOptionStrings>("filament_settings_id");
    std::string filament_name = "";
    auto extruders = this->extruders(true);
    if(!extruders.empty()) {
        // first extruder is the default extruder
        int extruder_id = extruders.front();
        if(filament_settings_id->values.size() > extruder_id) {
            filament_name = filament_settings_id->values[extruder_id];
        }
    }
    size_t end_pos = filament_name.find_first_of("@");
    if (end_pos != std::string::npos) {
        filament_name = filament_name.substr(0, end_pos);
    }
    config.set_key_value("filament_name", new ConfigOptionString(filament_name));

    return this->PrintBase::output_filename(m_config.filename_format.value, ".gcode", filename_base, &config);
}

std::string Print::get_model_name() const
{
    if (model().model_info != nullptr)
    {
        return model().model_info->model_name;
    } else {
        return "";
    }
}

std::string Print::get_plate_number_formatted() const
{
    std::string plate_number = std::to_string(get_plate_index() + 1);
    static const size_t n_zero = 2;

    return std::string(n_zero - std::min(n_zero, plate_number.length()), '0') + plate_number;
}

//BBS: add gcode file preload logic
void Print::set_gcode_file_ready()
{
    this->set_started(psGCodeExport);
	this->set_done(psGCodeExport);
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ <<  boost::format(": done");
}
//BBS: add gcode file preload logic
void Print::set_gcode_file_invalidated()
{
    this->invalidate_step(psGCodeExport);
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ <<  boost::format(": done");
}

//BBS: add gcode file preload logic
void Print::export_gcode_from_previous_file(const std::string& file, GCodeProcessorResult* result, ThumbnailsGeneratorCallback thumbnail_cb)
{
    {
        LifecycleEventContext ctx;
        ctx.id = std::to_string(m_model.id().id);
        ctx.name = get_model_name();
        ctx.code = LifecycleEvtCode::Ok;
        ctx.msg  = file;
        ctx.cancellation_check = [this]() { return canceled(); };
        fire_lifecycle_event(LifecycleEvent::GCodeExportStarted, ctx);
    }

    try {
        GCodeProcessor processor;
        processor.set_machine(machine());
        const Vec3d origin = this->get_plate_origin();
        processor.set_xy_offset(origin(0), origin(1));
        // Reloaded sliced projects re-estimate with the same nozzle-grouping slot context as the
        // original export; process_file re-derives the device-side nozzle grouping onto the result
        // (via ensure_nozzle_group_result), so the multi-nozzle send/monitor mapping survives here.
        if (result != nullptr && result->nozzle_group_result)
            processor.initialize_from_context(result->nozzle_group_result);
        processor.configure_exclusion_volume_path_check(this->config());
        //processor.enable_producers(true);
        processor.process_file(file);

        // filament seq is loaded from file, processor result will override the value
        auto filament_seq_loaded = result->filament_change_sequence;
        auto nozzle_seq_loaded   = result->nozzle_change_sequence;
        // Replaying the file does not run the original placeholder calculation.
        auto first_layer_bbox = result->first_layer_print_bbox;
        *result = std::move(processor.extract_result());
        result->filament_change_sequence = filament_seq_loaded;
        result->nozzle_change_sequence   = nozzle_seq_loaded;
        result->first_layer_print_bbox = first_layer_bbox;
    } catch (std::exception &ex) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ <<  boost::format(": found errors when process gcode file %1%") %file.c_str();
        {
            LifecycleEventContext ctx;
            ctx.id = std::to_string(m_model.id().id);
            ctx.name = get_model_name();
            ctx.code = LifecycleEvtCode::Error;
            ctx.msg  = file + "\n" + ex.what();
            ctx.cancellation_check = [this]() { return canceled(); };
            fire_lifecycle_event(LifecycleEvent::GCodeExportFinished, ctx);
        }
        throw Slic3r::RuntimeError(
            // TRN %1% is a file path.
            Slic3r::format(L("Failed to process the G-code file %1% from the previous 3MF file."), file) + "\n");
    }

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ <<  boost::format(":  process the G-code file %1% successfully")%file.c_str();

    {
        LifecycleEventContext ctx;
        ctx.id = std::to_string(m_model.id().id);
        ctx.name = get_model_name();
        ctx.code = LifecycleEvtCode::Ok;
        ctx.msg  = file;
        ctx.cancellation_check = [this]() { return canceled(); };
        fire_lifecycle_event(LifecycleEvent::GCodeExportFinished, ctx);
    }
}

void Print::reload_gcode_moves(GCodeProcessorResult* result) const
{
    GCodeProcessor processor;
    processor.set_machine(machine());
    const Vec3d origin = this->get_plate_origin();
    processor.set_xy_offset(origin(0), origin(1));
    // Estimate the per-move times with the same nozzle-grouping slot context as the export.
    if (result->nozzle_group_result)
        processor.initialize_from_context(result->nozzle_group_result);
    try {
        processor.process_file(result->filename);
    } catch (const std::exception& ex) {
        // The edited file is what gets printed, so failing to preview it must not fail the slice.
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << ": cannot re-read the G-code file " << result->filename << ": " << ex.what();
        std::lock_guard<std::mutex> lock(result->result_mutex);
        result->lines_ends.clear();
        return;
    }

    GCodeProcessorResult& reloaded = processor.result();
    std::lock_guard<std::mutex> lock(result->result_mutex);
    result->moves      = std::move(reloaded.moves);
    result->lines_ends = std::move(reloaded.lines_ends);
    // The moves' profile ids index the edited file's line profiles, and the script may have removed the metadata.
    result->overhang_line_profiles = std::move(reloaded.overhang_line_profiles);
    result->has_overhang_metadata  = reloaded.has_overhang_metadata;
}

int Print::object_skirt_loops(const Polygon *hull) const
{
    double initial_layer_print_height = this->skirt_first_layer_height();
    Flow flow                         = this->skirt_flow();
    float spacing                     = flow.spacing();
    double mm3_per_mm                 = flow.mm3_per_mm();

    std::vector<size_t> extruders;
    std::vector<double> extruders_e_per_mm;
    {
        auto set_extruders = this->extruders();
        extruders.reserve(set_extruders.size());
        extruders_e_per_mm.reserve(set_extruders.size());
        for (auto& extruder_id : set_extruders) {
            extruders.push_back(extruder_id);
            extruders_e_per_mm.push_back(
                Extruder((unsigned int) extruder_id, const_cast<PrintConfig*>(&m_config), m_config.single_extruder_multi_material)
                    .e_per_mm(mm3_per_mm));
        }
    }

    int skirt_loops = 0;

    float distance = float(scale_(m_config.skirt_distance.value - spacing / 2.));
    std::vector<coordf_t> extruded_length(extruders.size(), 0.);
    for (size_t i = m_config.skirt_loops, extruder_idx = 0; i > 0; --i) {
        // Offset the skirt outside.
        distance += float(scale_(spacing));
        // Generate the skirt centerline.
        Polygon loop;
        {
            // Orca: the hull already represents the occupied outline used for this skirt.
            Polygons loops = offset(*hull, distance, jtRound, float(scale_(0.1)));
            Geometry::simplify_polygons(loops, scale_(0.05), &loops);
            if (loops.empty())
                break;
            loop = loops.front();
        }
        // Extrude the skirt loop.
        ++skirt_loops;
        if (m_config.min_skirt_length.value > 0) {
            // The skirt length is limited. Sum the total amount of filament length extruded, in mm.
            extruded_length[extruder_idx] += unscale<double>(loop.length()) * extruders_e_per_mm[extruder_idx];
            if (extruded_length[extruder_idx] < m_config.min_skirt_length.value) {
                // Not extruded enough yet with the current extruder. Add another loop.
                if (i == 1)
                    ++i;
            } else {
                assert(extruded_length[extruder_idx] >= m_config.min_skirt_length.value);
                // Enough extruded with the current extruder. Extrude with the next one,
                // until the prescribed number of skirt loops is extruded.
                if (extruder_idx + 1 < extruders.size())
                    ++extruder_idx;
            }
        } else {
            // The skirt length is not limited, extrude the skirt with the 1st extruder only.
        }
    }
    return skirt_loops;
}


// Returns the offset of the skirt from the object, in mm.
float Print::object_skirt_offset(const Polygon* hull, const PrintObjectConfig* objconfig) const
{
    int skirt_loops;

    if (config().skirt_type == stCombined || // no object skirt
        m_objects.empty() ||                 // no objects at all
        (skirt_loops = (hull ? object_skirt_loops(hull) /*if there is a hull take into account minimal extrusion length*/ : config().skirt_loops)) == 0) // no skirt loops
        return 0;

    float max_nozzle_diameter = *std::max_element(m_config.nozzle_diameter.values.begin(), m_config.nozzle_diameter.values.end());
    float max_layer_height    = *std::max_element(config().max_layer_height.values.begin(), config().max_layer_height.values.end());
    float line_width = m_config.initial_layer_line_width.get_abs_value(max_nozzle_diameter);
    float object_skirt_witdh  = skirt_flow().width() + (skirt_loops - 1) * skirt_flow().spacing();
    float skirt_border        = config().skirt_distance + object_skirt_witdh;
    float object_skirt_offset = 0;

    if (objconfig) {
        if (objconfig->raft_layers > 0)
            // add raft expansion to skirt border if raft is enabled
            skirt_border += objconfig->raft_expansion;
        if (objconfig->raft_layers > 1)
            // for two or more raft layers, add support expansion
            skirt_border += objconfig->raft_first_layer_expansion;
    }

    if (is_all_objects_are_short())
        // just avoid skirts overlapping with each other, no object collision is possible because all objects are short
        object_skirt_offset = skirt_border * 2;
    else if (config().draft_shield == dsEnabled || config().skirt_height * max_layer_height > config().nozzle_height)
        // avoid collision with draft shield or skirt which is taller than nozzle height
        object_skirt_offset = config().skirt_distance + line_width*0.75;
    else if (skirt_border > config().extruder_clearance_radius / 2)
        // first argument prevents skirt overlap, second collision with other object
        object_skirt_offset = std::max(skirt_border / 2. ,skirt_border - config().extruder_clearance_radius / 2);
    else
        // avoid with other objects
        object_skirt_offset = skirt_border / 2;

    return object_skirt_offset;
}

DynamicConfig PrintStatistics::config() const
{
    DynamicConfig config;
    std::string normal_print_time = short_time(this->estimated_normal_print_time);
    std::string silent_print_time = short_time(this->estimated_silent_print_time);
    config.set_key_value("print_time", new ConfigOptionString(normal_print_time));
    config.set_key_value("normal_print_time", new ConfigOptionString(normal_print_time));
    config.set_key_value("silent_print_time", new ConfigOptionString(silent_print_time));
    config.set_key_value("used_filament",             new ConfigOptionFloat(this->total_used_filament / 1000.));
    config.set_key_value("extruded_volume",           new ConfigOptionFloat(this->total_extruded_volume));
    config.set_key_value("total_cost",                new ConfigOptionFloat(this->total_cost));
    config.set_key_value("total_toolchanges",         new ConfigOptionInt(this->total_toolchanges));
    config.set_key_value("total_weight",              new ConfigOptionFloat(this->total_weight));
    config.set_key_value("extruded_weight_total",     new ConfigOptionFloat(this->total_weight));
    config.set_key_value("extruded_volume_total",     new ConfigOptionFloat(this->total_extruded_volume));
    config.set_key_value("total_wipe_tower_cost",     new ConfigOptionFloat(this->total_wipe_tower_cost));
    config.set_key_value("total_wipe_tower_filament", new ConfigOptionFloat(this->total_wipe_tower_filament));
    config.set_key_value("initial_tool",              new ConfigOptionInt(static_cast<int>(this->initial_tool)));
    config.set_key_value("initial_extruder",          new ConfigOptionInt(static_cast<int>(this->initial_tool)));
    config.set_key_value("initial_no_support_extruder", new ConfigOptionInt(static_cast<int>(this->initial_no_support_tool)));
    config.set_key_value("printing_filament_types",   new ConfigOptionString(this->printing_filament_types));
    return config;
}

DynamicConfig PrintStatistics::placeholders()
{
    DynamicConfig config;
    for (const std::string key : {
        "print_time", "normal_print_time", "silent_print_time",
        "used_filament", "extruded_volume", "extruded_volume_total", "total_cost", "total_weight", "extruded_weight_total",
        "initial_tool", "initial_extruder", "initial_no_support_extruder", "total_toolchanges", "total_wipe_tower_cost", "total_wipe_tower_filament",
        "printing_filament_types"})
        config.set_key_value(key, new ConfigOptionString(std::string("{") + key + "}"));
    return config;
}

std::string PrintStatistics::finalize_output_path(const std::string &path_in) const
{
    std::string final_path;
    try {
        boost::filesystem::path path(path_in);
        DynamicConfig cfg = this->config();
        PlaceholderParser pp;
        std::string new_stem = pp.process(path.stem().string(), 0, &cfg);
        final_path = (path.parent_path() / (new_stem + path.extension().string())).string();
    } catch (const std::exception &ex) {
        BOOST_LOG_TRIVIAL(error) << "Failed to apply the print statistics to the export file name: " << ex.what();
        final_path = path_in;
    }
    return final_path;
}

const std::string PrintStatistics::FilamentUsedG     = "filament used [g]";
const std::string PrintStatistics::FilamentUsedGMask = "; filament used [g] =";

const std::string PrintStatistics::TotalFilamentUsedG          = "total filament used [g]";
const std::string PrintStatistics::TotalFilamentUsedGMask      = "; total filament used [g] =";
const std::string PrintStatistics::TotalFilamentUsedGValueMask = "; total filament used [g] = %.2lf\n";

const std::string PrintStatistics::FilamentUsedCm3     = "filament used [cm3]";
const std::string PrintStatistics::FilamentUsedCm3Mask = "; filament used [cm3] =";

const std::string PrintStatistics::FilamentUsedMm     = "filament used [mm]";
const std::string PrintStatistics::FilamentUsedMmMask = "; filament used [mm] =";

const std::string PrintStatistics::FilamentCost     = "filament cost";
const std::string PrintStatistics::FilamentCostMask = "; filament cost =";

const std::string PrintStatistics::TotalFilamentCost          = "total filament cost";
const std::string PrintStatistics::TotalFilamentCostMask      = "; total filament cost =";
const std::string PrintStatistics::TotalFilamentCostValueMask = "; total filament cost = %.2lf\n";

const std::string PrintStatistics::TotalFilamentUsedWipeTower     = "total filament used for wipe tower [g]";
const std::string PrintStatistics::TotalFilamentUsedWipeTowerValueMask = "; total filament used for wipe tower [g] = %.2lf\n";


/*add json export/import related functions */
#define JSON_POLYGON_CONTOUR                "contour"
#define JSON_POLYGON_HOLES                  "holes"
#define JSON_POINTS                 "points"
#define JSON_EXPOLYGON              "expolygon"
#define JSON_ARC_FITTING            "arc_fitting"
#define JSON_OBJECT_NAME            "name"
#define JSON_IDENTIFY_ID          "identify_id"


#define JSON_LAYERS                  "layers"
#define JSON_SUPPORT_LAYERS                  "support_layers"
#define JSON_TREE_SUPPORT_LAYERS                  "tree_support_layers"
#define JSON_LAYER_REGIONS                  "layer_regions"
#define JSON_FIRSTLAYER_GROUPS                  "first_layer_groups"

#define JSON_FIRSTLAYER_GROUP_ID                  "group_id"
#define JSON_FIRSTLAYER_GROUP_VOLUME_IDS          "volume_ids"
#define JSON_FIRSTLAYER_GROUP_SLICES               "slices"

#define JSON_LAYER_PRINT_Z            "print_z"
#define JSON_LAYER_SLICE_Z            "slice_z"
#define JSON_LAYER_HEIGHT             "height"
#define JSON_LAYER_ID                  "layer_id"
#define JSON_LAYER_SLICED_POLYGONS    "sliced_polygons"
#define JSON_LAYER_SLLICED_BBOXES      "sliced_bboxes"
#define JSON_LAYER_OVERHANG_POLYGONS    "overhang_polygons"
#define JSON_LAYER_OVERHANG_BBOX       "overhang_bbox"

#define JSON_SUPPORT_LAYER_ISLANDS                  "support_islands"
#define JSON_SUPPORT_LAYER_FILLS                    "support_fills"
#define JSON_SUPPORT_LAYER_INTERFACE_ID             "interface_id"
#define JSON_SUPPORT_LAYER_TYPE                     "support_type"

#define JSON_LAYER_REGION_CONFIG_HASH             "config_hash"
#define JSON_LAYER_REGION_SLICES                  "slices"
#define JSON_LAYER_REGION_RAW_SLICES              "raw_slices"
//#define JSON_LAYER_REGION_ENTITIES                "entities"
#define JSON_LAYER_REGION_THIN_FILLS                  "thin_fills"
#define JSON_LAYER_REGION_FILL_EXPOLYGONS             "fill_expolygons"
#define JSON_LAYER_REGION_FILL_SURFACES               "fill_surfaces"
#define JSON_LAYER_REGION_FILL_NO_OVERLAP             "fill_no_overlap_expolygons"
#define JSON_LAYER_REGION_UNSUPPORTED_BRIDGE_EDGES    "unsupported_bridge_edges"
#define JSON_LAYER_REGION_PERIMETERS                  "perimeters"
#define JSON_LAYER_REGION_FILLS                  "fills"



#define JSON_SURF_TYPE              "surface_type"
#define JSON_SURF_THICKNESS         "thickness"
#define JSON_SURF_THICKNESS_LAYER   "thickness_layers"
#define JSON_SURF_BRIDGE_ANGLE       "bridge_angle"
#define JSON_SURF_EXTRA_PERIMETERS   "extra_perimeters"

#define JSON_ARC_DATA                "arc_data"
#define JSON_ARC_START_INDEX         "start_index"
#define JSON_ARC_END_INDEX           "end_index"
#define JSON_ARC_PATH_TYPE           "path_type"

#define JSON_IS_ARC                  "is_arc"
#define JSON_ARC_LENGTH              "length"
#define JSON_ARC_ANGLE_RADIUS        "angle_radians"
#define JSON_ARC_POLAY_START_THETA   "polar_start_theta"
#define JSON_ARC_POLAY_END_THETA     "polar_end_theta"
#define JSON_ARC_START_POINT          "start_point"
#define JSON_ARC_END_POINT            "end_point"
#define JSON_ARC_DIRECTION            "direction"
#define JSON_ARC_RADIUS               "radius"
#define JSON_ARC_CENTER               "center"

//extrusions
#define JSON_EXTRUSION_ENTITY_TYPE             "entity_type"
#define JSON_EXTRUSION_NO_SORT                 "no_sort"
#define JSON_EXTRUSION_PRINT_BEFORE_WALLS      "print_before_walls"
#define JSON_EXTRUSION_PATHS                   "paths"
#define JSON_EXTRUSION_ENTITIES                "entities"
#define JSON_EXTRUSION_TYPE_PATH               "path"
#define JSON_EXTRUSION_TYPE_MULTIPATH          "multipath"
#define JSON_EXTRUSION_TYPE_LOOP               "loop"
#define JSON_EXTRUSION_TYPE_COLLECTION         "collection"
#define JSON_EXTRUSION_POLYLINE                "polyline"
#define JSON_EXTRUSION_MM3_PER_MM              "mm3_per_mm"
#define JSON_EXTRUSION_WIDTH                   "width"
#define JSON_EXTRUSION_HEIGHT                  "height"
#define JSON_EXTRUSION_ROLE                    "role"
#define JSON_EXTRUSION_NO_EXTRUSION            "no_extrusion"
#define JSON_EXTRUSION_LOOP_ROLE               "loop_role"


static void to_json(json& j, const Points& p_s) {
    for (const Point& p : p_s)
    {
        j.push_back(p.x());
        j.push_back(p.y());
    }
}

static void to_json(json& j, const BoundingBox& bb) {
    j.push_back(bb.min.x());
    j.push_back(bb.min.y());
    j.push_back(bb.max.x());
    j.push_back(bb.max.y());
}

static void to_json(json& j, const ExPolygon& polygon) {
    json contour_json = json::array(), holes_json = json::array();

    //contour
    const Polygon& slice_contour =   polygon.contour;
    contour_json = slice_contour.points;
    j[JSON_POLYGON_CONTOUR] = std::move(contour_json);

    //holes
    const Polygons& slice_holes =   polygon.holes;
    for (const Polygon& hole_polyon : slice_holes)
    {
        json hole_json = json::array();
        hole_json =  hole_polyon.points;
        holes_json.push_back(std::move(hole_json));
    }
    j[JSON_POLYGON_HOLES] = std::move(holes_json);
}

static void to_json(json& j, const Surface& surf) {
    j[JSON_EXPOLYGON] = surf.expolygon;
    j[JSON_SURF_TYPE] = surf.surface_type;
    j[JSON_SURF_THICKNESS] = surf.thickness;
    j[JSON_SURF_THICKNESS_LAYER] = surf.thickness_layers;
    j[JSON_SURF_BRIDGE_ANGLE] = surf.bridge_angle;
    j[JSON_SURF_EXTRA_PERIMETERS] = surf.extra_perimeters;
}

static void to_json(json& j, const ArcSegment& arc_seg) {
    json start_point_json = json::array(), end_point_json = json::array(), center_point_json = json::array();
    j[JSON_IS_ARC] = arc_seg.is_arc;
    j[JSON_ARC_LENGTH] = arc_seg.length;
    j[JSON_ARC_ANGLE_RADIUS] = arc_seg.angle_radians;
    j[JSON_ARC_POLAY_START_THETA] = arc_seg.polar_start_theta;
    j[JSON_ARC_POLAY_END_THETA] = arc_seg.polar_end_theta;
    start_point_json.push_back(arc_seg.start_point.x());
    start_point_json.push_back(arc_seg.start_point.y());
    j[JSON_ARC_START_POINT] = std::move(start_point_json);
    end_point_json.push_back(arc_seg.end_point.x());
    end_point_json.push_back(arc_seg.end_point.y());
    j[JSON_ARC_END_POINT] = std::move(end_point_json);
    j[JSON_ARC_DIRECTION] = arc_seg.direction;
    j[JSON_ARC_RADIUS] = arc_seg.radius;
    center_point_json.push_back(arc_seg.center.x());
    center_point_json.push_back(arc_seg.center.y());
    j[JSON_ARC_CENTER] = std::move(center_point_json);
}


static void to_json(json& j, const Polyline& poly_line) {
    json points_json = json::array(), fittings_json = json::array();
    points_json = poly_line.points;

    j[JSON_POINTS] = std::move(points_json);
    for (const PathFittingData& path_fitting : poly_line.fitting_result)
    {
        json fitting_json;
        fitting_json[JSON_ARC_START_INDEX] = path_fitting.start_point_index;
        fitting_json[JSON_ARC_END_INDEX] = path_fitting.end_point_index;
        fitting_json[JSON_ARC_PATH_TYPE] = path_fitting.path_type;
        if (path_fitting.arc_data.is_arc)
            fitting_json[JSON_ARC_DATA] = path_fitting.arc_data;

        fittings_json.push_back(std::move(fitting_json));
    }
    j[JSON_ARC_FITTING] = fittings_json;
}

static void to_json(json& j, const ExtrusionPath& extrusion_path) {
    j[JSON_EXTRUSION_POLYLINE] = extrusion_path.polyline;
    j[JSON_EXTRUSION_MM3_PER_MM] = extrusion_path.mm3_per_mm;
    j[JSON_EXTRUSION_WIDTH] = extrusion_path.width;
    j[JSON_EXTRUSION_HEIGHT] = extrusion_path.height;
    j[JSON_EXTRUSION_ROLE] = extrusion_path.role();
    j[JSON_EXTRUSION_NO_EXTRUSION] = extrusion_path.is_force_no_extrusion();
}

static bool convert_extrusion_to_json(json& entity_json, json& entity_paths_json, const ExtrusionEntity* extrusion_entity) {
    std::string path_type;
    const ExtrusionPath* path = NULL;
    const ExtrusionMultiPath* multipath = NULL;
    const ExtrusionLoop* loop = NULL;
    const ExtrusionEntityCollection* collection = dynamic_cast<const ExtrusionEntityCollection*>(extrusion_entity);

    if (!collection)
        path = dynamic_cast<const ExtrusionPath*>(extrusion_entity);

    if (!collection && !path)
        multipath = dynamic_cast<const ExtrusionMultiPath*>(extrusion_entity);

    if (!collection && !path && !multipath)
        loop = dynamic_cast<const ExtrusionLoop*>(extrusion_entity);

    path_type = path?JSON_EXTRUSION_TYPE_PATH:(multipath?JSON_EXTRUSION_TYPE_MULTIPATH:(loop?JSON_EXTRUSION_TYPE_LOOP:JSON_EXTRUSION_TYPE_COLLECTION));
    if (path_type.empty()) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(":invalid extrusion path type Found");
        return false;
    }

    entity_json[JSON_EXTRUSION_ENTITY_TYPE] = path_type;

    if (path) {
        json entity_path_json = *path;
        entity_paths_json.push_back(std::move(entity_path_json));
    }
    else if (multipath) {
        for (const ExtrusionPath& extrusion_path : multipath->paths)
        {
            json entity_path_json = extrusion_path;
            entity_paths_json.push_back(std::move(entity_path_json));
        }
    }
    else if (loop) {
        entity_json[JSON_EXTRUSION_LOOP_ROLE] = loop->loop_role();
        for (const ExtrusionPath& extrusion_path : loop->paths)
        {
            json entity_path_json = extrusion_path;
            entity_paths_json.push_back(std::move(entity_path_json));
        }
    }
    else {
        //recursive collections
        entity_json[JSON_EXTRUSION_NO_SORT] = collection->no_sort;
        entity_json[JSON_EXTRUSION_PRINT_BEFORE_WALLS] = collection->print_before_walls;
        for (const ExtrusionEntity* recursive_extrusion_entity : collection->entities) {
            json recursive_entity_json, recursive_entity_paths_json = json::array();
            bool ret = convert_extrusion_to_json(recursive_entity_json, recursive_entity_paths_json, recursive_extrusion_entity);
            if (!ret) {
                continue;
            }
            entity_paths_json.push_back(std::move(recursive_entity_json));
        }
    }

    if (collection)
        entity_json[JSON_EXTRUSION_ENTITIES] = std::move(entity_paths_json);
    else
        entity_json[JSON_EXTRUSION_PATHS] = std::move(entity_paths_json);
    return true;
}

static void to_json(json& j, const LayerRegion& layer_region) {
    json unsupported_bridge_edges_json = json::array(), slices_surfaces_json = json::array(), raw_slices_json = json::array(), thin_fills_json, thin_fill_entities_json = json::array();
    json fill_expolygons_json = json::array(), fill_no_overlap_expolygons_json = json::array(), fill_surfaces_json = json::array(), perimeters_json, perimeter_entities_json = json::array(), fills_json, fill_entities_json = json::array();

    j[JSON_LAYER_REGION_CONFIG_HASH] = layer_region.region().config_hash();
    //slices
    for (const Surface& slice_surface : layer_region.slices.surfaces) {
        json surface_json = slice_surface;
        slices_surfaces_json.push_back(std::move(surface_json));
    }
    j.push_back({JSON_LAYER_REGION_SLICES, std::move(slices_surfaces_json)});

    //raw_slices
    for (const ExPolygon& raw_slice_explogyon : layer_region.raw_slices) {
        json raw_polygon_json = raw_slice_explogyon;

        raw_slices_json.push_back(std::move(raw_polygon_json));
    }
    j.push_back({JSON_LAYER_REGION_RAW_SLICES, std::move(raw_slices_json)});

    //thin fills
    thin_fills_json[JSON_EXTRUSION_NO_SORT] = layer_region.thin_fills.no_sort;
    thin_fills_json[JSON_EXTRUSION_ENTITY_TYPE] = JSON_EXTRUSION_TYPE_COLLECTION;
    for (const ExtrusionEntity* extrusion_entity : layer_region.thin_fills.entities) {
        json thinfills_entity_json, thinfill_entity_paths_json = json::array();
        bool ret = convert_extrusion_to_json(thinfills_entity_json, thinfill_entity_paths_json, extrusion_entity);
        if (!ret) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(":error found at print_z %1%") % layer_region.layer()->print_z;
            continue;
        }

        thin_fill_entities_json.push_back(std::move(thinfills_entity_json));
    }
    thin_fills_json[JSON_EXTRUSION_ENTITIES] = std::move(thin_fill_entities_json);
    j.push_back({JSON_LAYER_REGION_THIN_FILLS, std::move(thin_fills_json)});

    //fill_expolygons
    for (const ExPolygon& fill_expolygon : layer_region.fill_expolygons) {
        json fill_expolygon_json = fill_expolygon;

        fill_expolygons_json.push_back(std::move(fill_expolygon_json));
    }
    j.push_back({JSON_LAYER_REGION_FILL_EXPOLYGONS, std::move(fill_expolygons_json)});

    //fill_surfaces
    for (const Surface& fill_surface : layer_region.fill_surfaces.surfaces) {
        json surface_json = fill_surface;
        fill_surfaces_json.push_back(std::move(surface_json));
    }
    j.push_back({JSON_LAYER_REGION_FILL_SURFACES, std::move(fill_surfaces_json)});

    //fill_no_overlap_expolygons
    for (const ExPolygon& fill_no_overlap_expolygon : layer_region.fill_no_overlap_expolygons) {
        json fill_no_overlap_expolygon_json = fill_no_overlap_expolygon;

        fill_no_overlap_expolygons_json.push_back(std::move(fill_no_overlap_expolygon_json));
    }
    j.push_back({JSON_LAYER_REGION_FILL_NO_OVERLAP, std::move(fill_no_overlap_expolygons_json)});

    //unsupported_bridge_edges
    for (const Polyline& poly_line : layer_region.unsupported_bridge_edges)
    {
        json polyline_json = poly_line;

        unsupported_bridge_edges_json.push_back(std::move(polyline_json));
    }
    j.push_back({JSON_LAYER_REGION_UNSUPPORTED_BRIDGE_EDGES, std::move(unsupported_bridge_edges_json)});

    //perimeters
    perimeters_json[JSON_EXTRUSION_NO_SORT] = layer_region.perimeters.no_sort;
    perimeters_json[JSON_EXTRUSION_ENTITY_TYPE] = JSON_EXTRUSION_TYPE_COLLECTION;
    for (const ExtrusionEntity* extrusion_entity : layer_region.perimeters.entities) {
        json perimeters_entity_json, perimeters_entity_paths_json = json::array();
        bool ret = convert_extrusion_to_json(perimeters_entity_json, perimeters_entity_paths_json, extrusion_entity);
        if (!ret)
            continue;

        perimeter_entities_json.push_back(std::move(perimeters_entity_json));
    }
    perimeters_json[JSON_EXTRUSION_ENTITIES] = std::move(perimeter_entities_json);
    j.push_back({JSON_LAYER_REGION_PERIMETERS, std::move(perimeters_json)});

    //fills
    fills_json[JSON_EXTRUSION_NO_SORT] = layer_region.fills.no_sort;
    fills_json[JSON_EXTRUSION_ENTITY_TYPE] = JSON_EXTRUSION_TYPE_COLLECTION;
    for (const ExtrusionEntity* extrusion_entity : layer_region.fills.entities) {
        json fill_entity_json, fill_entity_paths_json = json::array();
        bool ret = convert_extrusion_to_json(fill_entity_json, fill_entity_paths_json, extrusion_entity);
        if (!ret)
            continue;

        fill_entities_json.push_back(std::move(fill_entity_json));
    }
    fills_json[JSON_EXTRUSION_ENTITIES] = std::move(fill_entities_json);
    j.push_back({JSON_LAYER_REGION_FILLS, std::move(fills_json)});

    return;
}

static void to_json(json& j, const groupedVolumeSlices& first_layer_group) {
    json volumes_json = json::array(), slices_json = json::array();
    j[JSON_FIRSTLAYER_GROUP_ID] = first_layer_group.groupId;

    for (const ObjectID& obj_id : first_layer_group.volume_ids)
    {
        volumes_json.push_back(obj_id.id);
    }
    j[JSON_FIRSTLAYER_GROUP_VOLUME_IDS] = std::move(volumes_json);

    for (const ExPolygon& slice_expolygon : first_layer_group.slices) {
        json slice_expolygon_json = slice_expolygon;

        slices_json.push_back(std::move(slice_expolygon_json));
    }
    j[JSON_FIRSTLAYER_GROUP_SLICES] = std::move(slices_json);
}

//load apis from json
static void from_json(const json& j, Points& p_s) {
    int array_size = j.size();
    for (int index = 0; index < array_size/2; index++)
    {
        coord_t x = j[2*index], y = j[2*index+1];
        Point p(x, y);
        p_s.push_back(std::move(p));
    }
    return;
}

static void from_json(const json& j, BoundingBox& bbox) {
    bbox.min[0] = j[0];
    bbox.min[1] = j[1];
    bbox.max[0] = j[2];
    bbox.max[1] = j[3];
    bbox.defined = true;

    return;
}

static void from_json(const json& j, ExPolygon& polygon) {
    polygon.contour.points = j[JSON_POLYGON_CONTOUR];

    int holes_count = j[JSON_POLYGON_HOLES].size();
    for (int holes_index = 0; holes_index < holes_count; holes_index++)
    {
        Polygon poly;

        poly.points = j[JSON_POLYGON_HOLES][holes_index];
        polygon.holes.push_back(std::move(poly));
    }
    return;
}

static void from_json(const json& j, Surface& surf) {
    surf.expolygon = j[JSON_EXPOLYGON];
    surf.surface_type = j[JSON_SURF_TYPE];
    surf.thickness = j[JSON_SURF_THICKNESS];
    surf.thickness_layers = j[JSON_SURF_THICKNESS_LAYER];
    surf.bridge_angle = j[JSON_SURF_BRIDGE_ANGLE];
    surf.extra_perimeters = j[JSON_SURF_EXTRA_PERIMETERS];

    return;
}

static void from_json(const json& j, ArcSegment& arc_seg) {
    arc_seg.is_arc = j[JSON_IS_ARC];
    arc_seg.length = j[JSON_ARC_LENGTH];
    arc_seg.angle_radians = j[JSON_ARC_ANGLE_RADIUS];
    arc_seg.polar_start_theta = j[JSON_ARC_POLAY_START_THETA];
    arc_seg.polar_end_theta = j[JSON_ARC_POLAY_END_THETA];
    arc_seg.start_point.x() = j[JSON_ARC_START_POINT][0];
    arc_seg.start_point.y() = j[JSON_ARC_START_POINT][1];
    arc_seg.end_point.x() = j[JSON_ARC_END_POINT][0];
    arc_seg.end_point.y() = j[JSON_ARC_END_POINT][1];
    arc_seg.direction = j[JSON_ARC_DIRECTION];
    arc_seg.radius    = j[JSON_ARC_RADIUS];
    arc_seg.center.x() = j[JSON_ARC_CENTER][0];
    arc_seg.center.y() = j[JSON_ARC_CENTER][1];

    return;
}


static void from_json(const json& j, Polyline& poly_line) {
    poly_line.points = j[JSON_POINTS];

    int arc_fitting_count = j[JSON_ARC_FITTING].size();
    for (int arc_fitting_index = 0; arc_fitting_index < arc_fitting_count; arc_fitting_index++)
    {
        const json& fitting_json = j[JSON_ARC_FITTING][arc_fitting_index];
        PathFittingData path_fitting;
        path_fitting.start_point_index = fitting_json[JSON_ARC_START_INDEX];
        path_fitting.end_point_index = fitting_json[JSON_ARC_END_INDEX];
        path_fitting.path_type = fitting_json[JSON_ARC_PATH_TYPE];

        if (fitting_json.contains(JSON_ARC_DATA)) {
            path_fitting.arc_data = fitting_json[JSON_ARC_DATA];
        }

        poly_line.fitting_result.push_back(std::move(path_fitting));
    }
    return;
}

static void from_json(const json& j, ExtrusionPath& extrusion_path) {
    Polyline temp_polyline = j[JSON_EXTRUSION_POLYLINE];
    extrusion_path.polyline = Polyline3(temp_polyline);
    extrusion_path.mm3_per_mm             =    j[JSON_EXTRUSION_MM3_PER_MM];
    extrusion_path.width                  =    j[JSON_EXTRUSION_WIDTH];
    extrusion_path.height                 =    j[JSON_EXTRUSION_HEIGHT];
    extrusion_path.set_extrusion_role(j[JSON_EXTRUSION_ROLE]);
    extrusion_path.set_force_no_extrusion(j[JSON_EXTRUSION_NO_EXTRUSION]);
}

static bool convert_extrusion_from_json(const json& entity_json, ExtrusionEntityCollection& entity_collection) {
    std::string path_type = entity_json[JSON_EXTRUSION_ENTITY_TYPE];
    bool ret = false;

    if (path_type == JSON_EXTRUSION_TYPE_PATH) {
        ExtrusionPath* path = new ExtrusionPath();
        if (!path) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(": oom when new ExtrusionPath");
            return false;
        }
        *path = entity_json[JSON_EXTRUSION_PATHS][0];
        entity_collection.entities.push_back(path);
    }
    else if (path_type == JSON_EXTRUSION_TYPE_MULTIPATH) {
        ExtrusionMultiPath* multipath = new ExtrusionMultiPath();
        if (!multipath) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(": oom when new ExtrusionMultiPath");
            return false;
        }
        int paths_count = entity_json[JSON_EXTRUSION_PATHS].size();
        for (int path_index = 0; path_index < paths_count; path_index++)
        {
            ExtrusionPath path;
            path = entity_json[JSON_EXTRUSION_PATHS][path_index];
            multipath->paths.push_back(std::move(path));
        }
        entity_collection.entities.push_back(multipath);
    }
    else if (path_type == JSON_EXTRUSION_TYPE_LOOP) {
        ExtrusionLoop* loop = new ExtrusionLoop();
        if (!loop) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(": oom when new ExtrusionLoop");
            return false;
        }
        loop->set_loop_role(entity_json[JSON_EXTRUSION_LOOP_ROLE]);
        int paths_count = entity_json[JSON_EXTRUSION_PATHS].size();
        for (int path_index = 0; path_index < paths_count; path_index++)
        {
            ExtrusionPath path;
            path = entity_json[JSON_EXTRUSION_PATHS][path_index];
            loop->paths.push_back(std::move(path));
        }
        entity_collection.entities.push_back(loop);
    }
    else if (path_type == JSON_EXTRUSION_TYPE_COLLECTION) {
        ExtrusionEntityCollection* collection = new ExtrusionEntityCollection();
        if (!collection) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(": oom when new ExtrusionEntityCollection");
            return false;
        }
        collection->no_sort = entity_json[JSON_EXTRUSION_NO_SORT];
        collection->print_before_walls = entity_json.value(JSON_EXTRUSION_PRINT_BEFORE_WALLS, false);
        int entities_count = entity_json[JSON_EXTRUSION_ENTITIES].size();
        for (int entity_index = 0; entity_index < entities_count; entity_index++)
        {
            const json& entity_item_json = entity_json[JSON_EXTRUSION_ENTITIES][entity_index];
            ret = convert_extrusion_from_json(entity_item_json, *collection);
            if (!ret) {
                BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(": convert_extrusion_from_json failed");
                return false;
            }
        }
        entity_collection.entities.push_back(collection);
    }
    else {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(": unknown path type %1%")%path_type;
        return false;
    }

    return true;
}

static void convert_layer_region_from_json(const json& j, LayerRegion& layer_region) {
    //slices
    int slices_count = j[JSON_LAYER_REGION_SLICES].size();
    for (int slices_index = 0; slices_index < slices_count; slices_index++)
    {
        Surface surface;

        surface = j[JSON_LAYER_REGION_SLICES][slices_index];
        layer_region.slices.surfaces.push_back(std::move(surface));
    }

    //raw_slices
    int raw_slices_count = j[JSON_LAYER_REGION_RAW_SLICES].size();
    for (int raw_slices_index = 0; raw_slices_index < raw_slices_count; raw_slices_index++)
    {
        ExPolygon polygon;

        polygon = j[JSON_LAYER_REGION_RAW_SLICES][raw_slices_index];
        layer_region.raw_slices.push_back(std::move(polygon));
    }

    //thin fills
    layer_region.thin_fills.no_sort = j[JSON_LAYER_REGION_THIN_FILLS][JSON_EXTRUSION_NO_SORT];
    int thinfills_entities_count = j[JSON_LAYER_REGION_THIN_FILLS][JSON_EXTRUSION_ENTITIES].size();
    for (int thinfills_entities_index = 0; thinfills_entities_index < thinfills_entities_count; thinfills_entities_index++)
    {
        const json& extrusion_entity_json =  j[JSON_LAYER_REGION_THIN_FILLS][JSON_EXTRUSION_ENTITIES][thinfills_entities_index];
        bool ret = convert_extrusion_from_json(extrusion_entity_json, layer_region.thin_fills);
        if (!ret) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(":error parsing thin_fills found at layer %1%, print_z %2%") %layer_region.layer()->id() %layer_region.layer()->print_z;
            char error_buf[1024];
            ::sprintf(error_buf, "Error while parsing thin_fills at layer %zu, print_z %f", layer_region.layer()->id(), layer_region.layer()->print_z);
            throw Slic3r::FileIOError(error_buf);
        }
    }

    //fill_expolygons
    int fill_expolygons_count = j[JSON_LAYER_REGION_FILL_EXPOLYGONS].size();
    for (int fill_expolygons_index = 0; fill_expolygons_index < fill_expolygons_count; fill_expolygons_index++)
    {
        ExPolygon polygon;

        polygon = j[JSON_LAYER_REGION_FILL_EXPOLYGONS][fill_expolygons_index];
        layer_region.fill_expolygons.push_back(std::move(polygon));
    }

    //fill_surfaces
    int fill_surfaces_count = j[JSON_LAYER_REGION_FILL_SURFACES].size();
    for (int fill_surfaces_index = 0; fill_surfaces_index < fill_surfaces_count; fill_surfaces_index++)
    {
        Surface surface;

        surface = j[JSON_LAYER_REGION_FILL_SURFACES][fill_surfaces_index];
        layer_region.fill_surfaces.surfaces.push_back(std::move(surface));
    }

    //fill_no_overlap_expolygons
    int fill_no_overlap_expolygons_count = j[JSON_LAYER_REGION_FILL_NO_OVERLAP].size();
    for (int fill_no_overlap_expolygons_index = 0; fill_no_overlap_expolygons_index < fill_no_overlap_expolygons_count; fill_no_overlap_expolygons_index++)
    {
        ExPolygon polygon;

        polygon = j[JSON_LAYER_REGION_FILL_NO_OVERLAP][fill_no_overlap_expolygons_index];
        layer_region.fill_no_overlap_expolygons.push_back(std::move(polygon));
    }

    //unsupported_bridge_edges
    int unsupported_bridge_edges_count = j[JSON_LAYER_REGION_UNSUPPORTED_BRIDGE_EDGES].size();
    for (int unsupported_bridge_edges_index = 0; unsupported_bridge_edges_index < unsupported_bridge_edges_count; unsupported_bridge_edges_index++)
    {
        Polyline polyline;

        polyline = j[JSON_LAYER_REGION_UNSUPPORTED_BRIDGE_EDGES][unsupported_bridge_edges_index];
        layer_region.unsupported_bridge_edges.push_back(std::move(polyline));
    }

    //perimeters
    layer_region.perimeters.no_sort = j[JSON_LAYER_REGION_PERIMETERS][JSON_EXTRUSION_NO_SORT];
    int perimeters_entities_count = j[JSON_LAYER_REGION_PERIMETERS][JSON_EXTRUSION_ENTITIES].size();
    for (int perimeters_entities_index = 0; perimeters_entities_index < perimeters_entities_count; perimeters_entities_index++)
    {
        const json& extrusion_entity_json =  j[JSON_LAYER_REGION_PERIMETERS][JSON_EXTRUSION_ENTITIES][perimeters_entities_index];
        bool ret = convert_extrusion_from_json(extrusion_entity_json, layer_region.perimeters);
        if (!ret) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(": error parsing perimeters found at layer %1%, print_z %2%") %layer_region.layer()->id() %layer_region.layer()->print_z;
            char error_buf[1024];
            ::sprintf(error_buf, "Error while parsing perimeters at layer %zu, print_z %f", layer_region.layer()->id(), layer_region.layer()->print_z);
            throw Slic3r::FileIOError(error_buf);
        }
    }

    //fills
    layer_region.fills.no_sort = j[JSON_LAYER_REGION_FILLS][JSON_EXTRUSION_NO_SORT];
    int fills_entities_count = j[JSON_LAYER_REGION_FILLS][JSON_EXTRUSION_ENTITIES].size();
    for (int fills_entities_index = 0; fills_entities_index < fills_entities_count; fills_entities_index++)
    {
        const json& extrusion_entity_json =  j[JSON_LAYER_REGION_FILLS][JSON_EXTRUSION_ENTITIES][fills_entities_index];
        bool ret = convert_extrusion_from_json(extrusion_entity_json, layer_region.fills);
        if (!ret) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(": error parsing fills found at layer %1%, print_z %2%") %layer_region.layer()->id() %layer_region.layer()->print_z;
            char error_buf[1024];
            ::sprintf(error_buf, "Error while parsing fills at layer %zu, print_z %f", layer_region.layer()->id(), layer_region.layer()->print_z);
            throw Slic3r::FileIOError(error_buf);
        }
    }

    return;
}


void extract_layer(const json& layer_json, Layer& layer) {
    //slice_polygons
    int slice_polygons_count = layer_json[JSON_LAYER_SLICED_POLYGONS].size();
    for (int polygon_index = 0; polygon_index < slice_polygons_count; polygon_index++)
    {
        ExPolygon polygon;

        polygon = layer_json[JSON_LAYER_SLICED_POLYGONS][polygon_index];
        layer.lslices.push_back(std::move(polygon));
    }

    //slice_bboxes
    int sliced_bboxes_count = layer_json[JSON_LAYER_SLLICED_BBOXES].size();
    for (int bbox_index = 0; bbox_index < sliced_bboxes_count; bbox_index++)
    {
        BoundingBox bbox;

        bbox = layer_json[JSON_LAYER_SLLICED_BBOXES][bbox_index];
        layer.lslices_bboxes.push_back(std::move(bbox));
    }

    //overhang_polygons
    int overhang_polygons_count = layer_json[JSON_LAYER_OVERHANG_POLYGONS].size();
    for (int polygon_index = 0; polygon_index < overhang_polygons_count; polygon_index++)
    {
        ExPolygon polygon;

        polygon = layer_json[JSON_LAYER_OVERHANG_POLYGONS][polygon_index];
        layer.loverhangs.push_back(std::move(polygon));
    }

    //overhang_box
    layer.loverhangs_bbox = layer_json[JSON_LAYER_OVERHANG_BBOX];

    //layer_regions
    int layer_region_count = layer.region_count();
    for (int layer_region_index = 0; layer_region_index < layer_region_count; layer_region_index++)
    {
        LayerRegion* layer_region = layer.get_region(layer_region_index);
        const json& layer_region_json = layer_json[JSON_LAYER_REGIONS][layer_region_index];
        convert_layer_region_from_json(layer_region_json, *layer_region);

        //LayerRegion layer_region = layer_json[JSON_LAYER_REGIONS][layer_region_index];
    }

    return;
}

void extract_support_layer(const json& support_layer_json, SupportLayer& support_layer) {
    extract_layer(support_layer_json, support_layer);

    support_layer.support_type = support_layer_json[JSON_SUPPORT_LAYER_TYPE];
    //support_islands
    int islands_count = support_layer_json[JSON_SUPPORT_LAYER_ISLANDS].size();
    for (int islands_index = 0; islands_index < islands_count; islands_index++)
    {
        ExPolygon polygon;

        polygon = support_layer_json[JSON_SUPPORT_LAYER_ISLANDS][islands_index];
        support_layer.support_islands.push_back(std::move(polygon));
    }

    //support_fills
    support_layer.support_fills.no_sort = support_layer_json[JSON_SUPPORT_LAYER_FILLS][JSON_EXTRUSION_NO_SORT];
    int support_fills_entities_count = support_layer_json[JSON_SUPPORT_LAYER_FILLS][JSON_EXTRUSION_ENTITIES].size();
    for (int support_fills_entities_index = 0; support_fills_entities_index < support_fills_entities_count; support_fills_entities_index++)
    {
        const json& extrusion_entity_json =  support_layer_json[JSON_SUPPORT_LAYER_FILLS][JSON_EXTRUSION_ENTITIES][support_fills_entities_index];
        bool ret = convert_extrusion_from_json(extrusion_entity_json, support_layer.support_fills);
        if (!ret) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__ << boost::format(": error parsing fills found at support_layer %1%, print_z %2%")%support_layer.id() %support_layer.print_z;
            char error_buf[1024];
            ::sprintf(error_buf, "Error while parsing fills at support_layer %zu, print_z %f", support_layer.id(), support_layer.print_z);
            throw Slic3r::FileIOError(error_buf);
        }
    }

    return;
}

static void from_json(const json& j, groupedVolumeSlices& firstlayer_group)
{
    firstlayer_group.groupId               =   j[JSON_FIRSTLAYER_GROUP_ID];

    int volume_count = j[JSON_FIRSTLAYER_GROUP_VOLUME_IDS].size();
    for (int volume_index = 0; volume_index < volume_count; volume_index++)
    {
        ObjectID obj_id;

        obj_id.id = j[JSON_FIRSTLAYER_GROUP_VOLUME_IDS][volume_index];
        firstlayer_group.volume_ids.push_back(std::move(obj_id));
    }

    int slices_count = j[JSON_FIRSTLAYER_GROUP_SLICES].size();
    for (int slice_index = 0; slice_index < slices_count; slice_index++)
    {
        ExPolygon polygon;

        polygon = j[JSON_FIRSTLAYER_GROUP_SLICES][slice_index];
        firstlayer_group.slices.push_back(std::move(polygon));
    }
}

int Print::export_cached_data(const std::string& directory, bool with_space)
{
    int ret = 0;
    boost::filesystem::path directory_path(directory);

    auto convert_layer_to_json = [](json& layer_json, const Layer* layer) {
        json slice_polygons_json = json::array(), slice_bboxs_json = json::array(), overhang_polygons_json = json::array(), layer_regions_json = json::array();
        layer_json[JSON_LAYER_PRINT_Z] = layer->print_z;
        layer_json[JSON_LAYER_HEIGHT] = layer->height;
        layer_json[JSON_LAYER_SLICE_Z] = layer->slice_z;
        layer_json[JSON_LAYER_ID] = layer->id();
        //layer_json["slicing_errors"] = layer->slicing_errors;

        //sliced_polygons
        for (const ExPolygon& slice_polygon : layer->lslices) {
            json slice_polygon_json = slice_polygon;
            slice_polygons_json.push_back(std::move(slice_polygon_json));
        }
        layer_json[JSON_LAYER_SLICED_POLYGONS] = std::move(slice_polygons_json);

        //sliced_bbox
        for (const BoundingBox& slice_bbox : layer->lslices_bboxes) {
            json bbox_json = json::array();

            bbox_json = slice_bbox;
            slice_bboxs_json.push_back(std::move(bbox_json));
        }
        layer_json[JSON_LAYER_SLLICED_BBOXES] = std::move(slice_bboxs_json);

        //overhang_polygons
        for (const ExPolygon& overhang_polygon : layer->loverhangs) {
            json overhang_polygon_json = overhang_polygon;
            overhang_polygons_json.push_back(std::move(overhang_polygon_json));
        }
        layer_json[JSON_LAYER_OVERHANG_POLYGONS] = std::move(overhang_polygons_json);

        //overhang_box
        layer_json[JSON_LAYER_OVERHANG_BBOX] = layer->loverhangs_bbox;

        for (const LayerRegion *layer_region : layer->regions()) {
            json region_json = *layer_region;

            layer_regions_json.push_back(std::move(region_json));
        }
        layer_json[JSON_LAYER_REGIONS] = std::move(layer_regions_json);

        return;
    };

    //firstly clear this directory
    if (fs::exists(directory_path)) {
        fs::remove_all(directory_path);
    }
    try {
        if (!fs::create_directory(directory_path)) {
            BOOST_LOG_TRIVIAL(error) << boost::format("create directory %1% failed")%directory;
            return CLI_EXPORT_CACHE_DIRECTORY_CREATE_FAILED;
        }
    }
    catch (...)
    {
        BOOST_LOG_TRIVIAL(error) << boost::format("create directory %1% failed")%directory;
        return CLI_EXPORT_CACHE_DIRECTORY_CREATE_FAILED;
    }

    int count = 0;
    std::vector<std::string> filename_vector;
    std::vector<json> json_vector;
    for (PrintObject *obj : m_objects) {
        const ModelObject* model_obj = obj->model_object();
        if (obj->get_shared_object()) {
            BOOST_LOG_TRIVIAL(info) << boost::format("shared object %1%, skip directly")%model_obj->name;
            continue;
        }

        const PrintInstance &print_instance = obj->instances()[0];
        const ModelInstance *model_instance = print_instance.model_instance;
        size_t identify_id = (model_instance->loaded_id > 0)?model_instance->loaded_id: model_instance->id().id;
        std::string file_name = directory +"/obj_"+std::to_string(identify_id)+".json";

        BOOST_LOG_TRIVIAL(info) << boost::format("begin to dump object %1%, identify_id %2% to %3%")%model_obj->name %identify_id %file_name;

        try {
            json root_json, layers_json = json::array(), support_layers_json = json::array(), first_layer_groups = json::array();

            root_json[JSON_OBJECT_NAME] = model_obj->name;
            root_json[JSON_IDENTIFY_ID] = identify_id;

            //export the layers
            std::vector<json> layers_json_vector(obj->layer_count());
            tbb::parallel_for(
                tbb::blocked_range<size_t>(0, obj->layer_count()),
                [&layers_json_vector, obj, convert_layer_to_json](const tbb::blocked_range<size_t>& layer_range) {
                    for (size_t layer_index = layer_range.begin(); layer_index < layer_range.end(); ++ layer_index) {
                        const Layer *layer = obj->get_layer(layer_index);
                        json layer_json;
                        convert_layer_to_json(layer_json, layer);
                        layers_json_vector[layer_index] = std::move(layer_json);
                    }
                }
            );
            for (int l_index = 0; l_index < layers_json_vector.size(); l_index++) {
                layers_json.push_back(std::move(layers_json_vector[l_index]));
            }
            layers_json_vector.clear();
            /*for (const Layer *layer : obj->layers()) {
                // for each layer
                json layer_json;

                convert_layer_to_json(layer_json, layer);

                layers_json.push_back(std::move(layer_json));
            }*/

            root_json[JSON_LAYERS] = std::move(layers_json);

            //export the support layers
            std::vector<json> support_layers_json_vector(obj->support_layer_count());
            tbb::parallel_for(
                tbb::blocked_range<size_t>(0, obj->support_layer_count()),
                [&support_layers_json_vector, obj, convert_layer_to_json](const tbb::blocked_range<size_t>& support_layer_range) {
                    for (size_t s_layer_index = support_layer_range.begin(); s_layer_index < support_layer_range.end(); ++ s_layer_index) {
                        const SupportLayer *support_layer = obj->get_support_layer(s_layer_index);
                        json support_layer_json, support_islands_json = json::array(), support_fills_json, supportfills_entities_json = json::array();

                        convert_layer_to_json(support_layer_json, support_layer);

                        support_layer_json[JSON_SUPPORT_LAYER_INTERFACE_ID] = support_layer->interface_id();
                        support_layer_json[JSON_SUPPORT_LAYER_TYPE] = support_layer->support_type;

                        //support_islands
                        for (const ExPolygon& support_island : support_layer->support_islands) {
                            json support_island_json = support_island;
                            support_islands_json.push_back(std::move(support_island_json));
                        }
                        support_layer_json[JSON_SUPPORT_LAYER_ISLANDS] = std::move(support_islands_json);

                        //support_fills
                        support_fills_json[JSON_EXTRUSION_NO_SORT] = support_layer->support_fills.no_sort;
                        support_fills_json[JSON_EXTRUSION_ENTITY_TYPE] = JSON_EXTRUSION_TYPE_COLLECTION;
                        for (const ExtrusionEntity* extrusion_entity : support_layer->support_fills.entities) {
                            json supportfill_entity_json, supportfill_entity_paths_json = json::array();
                            bool ret = convert_extrusion_to_json(supportfill_entity_json, supportfill_entity_paths_json, extrusion_entity);
                            if (!ret)
                                continue;

                            supportfills_entities_json.push_back(std::move(supportfill_entity_json));
                        }
                        support_fills_json[JSON_EXTRUSION_ENTITIES] = std::move(supportfills_entities_json);
                        support_layer_json[JSON_SUPPORT_LAYER_FILLS] = std::move(support_fills_json);

                        support_layers_json_vector[s_layer_index] = std::move(support_layer_json);
                    }
                }
            );
            for (int s_index = 0; s_index < support_layers_json_vector.size(); s_index++) {
                support_layers_json.push_back(std::move(support_layers_json_vector[s_index]));
            }
            support_layers_json_vector.clear();

            /*for (const SupportLayer *support_layer : obj->support_layers()) {
                json support_layer_json, support_islands_json = json::array(), support_fills_json, supportfills_entities_json = json::array();

                convert_layer_to_json(support_layer_json, support_layer);

                support_layer_json[JSON_SUPPORT_LAYER_INTERFACE_ID] = support_layer->interface_id();

                //support_islands
                for (const ExPolygon& support_island : support_layer->support_islands.expolygons) {
                    json support_island_json = support_island;
                    support_islands_json.push_back(std::move(support_island_json));
                }
                support_layer_json[JSON_SUPPORT_LAYER_ISLANDS] = std::move(support_islands_json);

                //support_fills
                support_fills_json[JSON_EXTRUSION_NO_SORT] = support_layer->support_fills.no_sort;
                support_fills_json[JSON_EXTRUSION_ENTITY_TYPE] = JSON_EXTRUSION_TYPE_COLLECTION;
                for (const ExtrusionEntity* extrusion_entity : support_layer->support_fills.entities) {
                    json supportfill_entity_json, supportfill_entity_paths_json = json::array();
                    bool ret = convert_extrusion_to_json(supportfill_entity_json, supportfill_entity_paths_json, extrusion_entity);
                    if (!ret)
                        continue;

                    supportfills_entities_json.push_back(std::move(supportfill_entity_json));
                }
                support_fills_json[JSON_EXTRUSION_ENTITIES] = std::move(supportfills_entities_json);
                support_layer_json[JSON_SUPPORT_LAYER_FILLS] = std::move(support_fills_json);

                support_layers_json.push_back(std::move(support_layer_json));
            } // for each layer*/
            root_json[JSON_SUPPORT_LAYERS] = std::move(support_layers_json);

            const std::vector<groupedVolumeSlices> &first_layer_obj_groups =  obj->firstLayerObjGroups();
            for (size_t s_group_index = 0; s_group_index < first_layer_obj_groups.size(); ++ s_group_index) {
                groupedVolumeSlices group = first_layer_obj_groups[s_group_index];

                //convert the id
                for (ObjectID& obj_id : group.volume_ids)
                {
                    const ModelVolume* currentModelVolumePtr = nullptr;
                    //BBS: support shared object logic
                    const PrintObject* shared_object = obj->get_shared_object();
                    if (!shared_object)
                        shared_object = obj;
                    const ModelVolumePtrs& volumes_ptr = shared_object->model_object()->volumes;
                    size_t volume_count = volumes_ptr.size();
                    for (size_t index = 0; index < volume_count; index ++) {
                        currentModelVolumePtr = volumes_ptr[index];
                        if (currentModelVolumePtr->id() == obj_id) {
                            obj_id.id = index;
                            break;
                        }
                    }
                }

                json first_layer_group_json;

                first_layer_group_json = group;
                first_layer_groups.push_back(std::move(first_layer_group_json));
            }
            root_json[JSON_FIRSTLAYER_GROUPS] = std::move(first_layer_groups);

            filename_vector.push_back(file_name);
            json_vector.push_back(std::move(root_json));
            /*boost::nowide::ofstream c;
            c.open(file_name, std::ios::out | std::ios::trunc);
            if (with_space)
                c << root_json.dump(1, '\t') << std::endl;
            else
                c << root_json.dump(0) << std::endl;
            c.close();*/
            count ++;
            BOOST_LOG_TRIVIAL(info) << boost::format("will dump object %1%'s json to %2%.")%model_obj->name%file_name;
        }
        catch(std::exception &err) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__<< ": save to "<<file_name<<" got a generic exception, reason = " << err.what();
            ret = CLI_EXPORT_CACHE_WRITE_FAILED;
        }
    }

    boost::mutex mutex;
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, filename_vector.size()),
        [filename_vector, &json_vector, with_space, &ret, &mutex](const tbb::blocked_range<size_t>& output_range) {
            for (size_t object_index = output_range.begin(); object_index < output_range.end(); ++ object_index) {
                try {
                    boost::nowide::ofstream c;
                    c.open(filename_vector[object_index], std::ios::out | std::ios::trunc);
                    if (with_space)
                        c << json_vector[object_index].dump(1, '\t') << std::endl;
                    else
                        c << json_vector[object_index].dump(0) << std::endl;
                    c.close();
                }
                catch(std::exception &err) {
                    BOOST_LOG_TRIVIAL(error) << __FUNCTION__<< ": save to "<<filename_vector[object_index]<<" got a generic exception, reason = " << err.what();
                    boost::unique_lock l(mutex);
                    ret = CLI_EXPORT_CACHE_WRITE_FAILED;
                }
            }
        }
    );

    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": total printobject count %1%, saved %2%, ret=%3%")%m_objects.size() %count %ret;
    return ret;
}


int Print::load_cached_data(const std::string& directory)
{
    int ret = 0;
    boost::filesystem::path directory_path(directory);

    if (!fs::exists(directory_path)) {
        BOOST_LOG_TRIVIAL(info) << boost::format("directory %1% not exist.")%directory;
        return CLI_IMPORT_CACHE_NOT_FOUND;
    }

    auto find_region = [](PrintObject* object, size_t config_hash) -> const PrintRegion* {
        int regions_count = object->num_printing_regions();
        for (int index = 0; index < regions_count; index++ )
        {
            const PrintRegion&  print_region = object->printing_region(index);
            if (print_region.config_hash() == config_hash ) {
                return &print_region;
            }
        }
        return NULL;
    };

    int count = 0;
    std::vector<std::pair<std::string, PrintObject*>> object_filenames;
    for (PrintObject *obj : m_objects) {
        const ModelObject* model_obj = obj->model_object();
        const PrintInstance &print_instance = obj->instances()[0];
        const ModelInstance *model_instance = print_instance.model_instance;

        obj->clear_layers();
        obj->clear_support_layers();

        int identify_id = model_instance->loaded_id;
        if (identify_id <= 0) {
            //for old 3mf
            identify_id = model_instance->id().id;
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": object %1%'s loaded_id is 0, need to use the instance_id %2%")%model_obj->name %identify_id;
            //continue;
        }
        std::string file_name = directory +"/obj_"+std::to_string(identify_id)+".json";

        if (!fs::exists(file_name)) {
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<<boost::format(": file %1% not exist, maybe a shared object, skip it")%file_name;
            continue;
        }
        object_filenames.push_back({file_name, obj});
    }

    boost::mutex mutex;
    std::vector<json> object_jsons(object_filenames.size());
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, object_filenames.size()),
        [object_filenames, &ret, &object_jsons, &mutex](const tbb::blocked_range<size_t>& filename_range) {
            for (size_t filename_index = filename_range.begin(); filename_index < filename_range.end(); ++ filename_index) {
                try {
                    json root_json;
                    boost::nowide::ifstream ifs(object_filenames[filename_index].first);
                    ifs >> root_json;
                    object_jsons[filename_index] = std::move(root_json);
                }
                catch(std::exception &err) {
                    BOOST_LOG_TRIVIAL(error) << __FUNCTION__<< ": load from "<<object_filenames[filename_index].first<<" got a generic exception, reason = " << err.what();
                    boost::unique_lock l(mutex);
                    ret = CLI_IMPORT_CACHE_LOAD_FAILED;
                }
            }
        }
    );

    if (ret) {
        BOOST_LOG_TRIVIAL(error) << __FUNCTION__<< boost::format(": load json failed.");
        return ret;
    }

    for (int obj_index = 0; obj_index < object_jsons.size(); obj_index++) {
        json& root_json = object_jsons[obj_index];
        PrintObject *obj = object_filenames[obj_index].second;

        try {
            //boost::nowide::ifstream ifs(file_name);
            //ifs >> root_json;

            std::string name = root_json.at(JSON_OBJECT_NAME);
            int identify_id = root_json.at(JSON_IDENTIFY_ID);
            int layer_count = 0, support_layer_count = 0, firstlayer_group_count = 0;

            layer_count = root_json[JSON_LAYERS].size();
            support_layer_count = root_json[JSON_SUPPORT_LAYERS].size();
            firstlayer_group_count = root_json[JSON_FIRSTLAYER_GROUPS].size();

            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<<boost::format(":will load %1%, identify_id %2%, layer_count %3%, support_layer_count %4%, firstlayer_group_count %5%")
                %name %identify_id %layer_count %support_layer_count %firstlayer_group_count;

            Layer* previous_layer = NULL;
            //create layer and layer regions
            for (int index = 0; index < layer_count; index++)
            {
                json& layer_json = root_json[JSON_LAYERS][index];
                Layer* new_layer = obj->add_layer(layer_json[JSON_LAYER_ID], layer_json[JSON_LAYER_HEIGHT], layer_json[JSON_LAYER_PRINT_Z], layer_json[JSON_LAYER_SLICE_Z]);
                if (!new_layer) {
                    BOOST_LOG_TRIVIAL(error) <<__FUNCTION__<< boost::format(":create_layer failed, out of memory");
                    return CLI_OUT_OF_MEMORY;
                }
                if (previous_layer) {
                    previous_layer->upper_layer = new_layer;
                    new_layer->lower_layer = previous_layer;
                }
                previous_layer = new_layer;

                //layer regions
                int layer_regions_count = layer_json[JSON_LAYER_REGIONS].size();
                for (int region_index = 0; region_index < layer_regions_count; region_index++)
                {
                    json& region_json = layer_json[JSON_LAYER_REGIONS][region_index];
                    size_t config_hash = region_json[JSON_LAYER_REGION_CONFIG_HASH];
                    const PrintRegion *print_region = find_region(obj, config_hash);

                    if (!print_region){
                        BOOST_LOG_TRIVIAL(error) <<__FUNCTION__<< boost::format(":can not find print region of object %1%, layer %2%, print_z %3%, layer_region %4%")
                            %name % index %new_layer->print_z %region_index;
                        //delete new_layer;
                        return CLI_IMPORT_CACHE_DATA_CAN_NOT_USE;
                    }

                    new_layer->add_region(print_region);
                }

            }

            //load the layer data parallel
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<<boost::format(": load the layers in parallel");
            tbb::parallel_for(
                tbb::blocked_range<size_t>(0, obj->layer_count()),
                [&root_json, &obj](const tbb::blocked_range<size_t>& layer_range) {
                    for (size_t layer_index = layer_range.begin(); layer_index < layer_range.end(); ++ layer_index) {
                        const json& layer_json = root_json[JSON_LAYERS][layer_index];
                        Layer* layer = obj->get_layer(layer_index);
                        extract_layer(layer_json, *layer);
                    }
                }
            );

            //support layers
            Layer* previous_support_layer = NULL;
            //create support_layers
            for (int index = 0; index < support_layer_count; index++)
            {
                json& layer_json = root_json[JSON_SUPPORT_LAYERS][index];
                SupportLayer* new_support_layer = obj->add_support_layer(layer_json[JSON_LAYER_ID], layer_json[JSON_SUPPORT_LAYER_INTERFACE_ID], layer_json[JSON_LAYER_HEIGHT], layer_json[JSON_LAYER_PRINT_Z]);
                if (!new_support_layer) {
                    BOOST_LOG_TRIVIAL(error) <<__FUNCTION__<< boost::format(":add_support_layer failed, out of memory");
                    return CLI_OUT_OF_MEMORY;
                }
                if (previous_support_layer) {
                    previous_support_layer->upper_layer = new_support_layer;
                    new_support_layer->lower_layer = previous_support_layer;
                }
                previous_support_layer = new_support_layer;
            }

            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": finished load layers, start to load support_layers.");
            tbb::parallel_for(
                tbb::blocked_range<size_t>(0, obj->support_layer_count()),
                [&root_json, &obj](const tbb::blocked_range<size_t>& support_layer_range) {
                    for (size_t layer_index = support_layer_range.begin(); layer_index < support_layer_range.end(); ++ layer_index) {
                        const json& layer_json = root_json[JSON_SUPPORT_LAYERS][layer_index];
                        SupportLayer* support_layer = obj->get_support_layer(layer_index);
                        extract_support_layer(layer_json, *support_layer);
                    }
                }
            );

            //load first group volumes
            std::vector<groupedVolumeSlices>& firstlayer_objgroups = obj->firstLayerObjGroupsMod();
            for (int index = 0; index < firstlayer_group_count; index++)
            {
                json& firstlayer_group_json = root_json[JSON_FIRSTLAYER_GROUPS][index];
                groupedVolumeSlices firstlayer_group = firstlayer_group_json;
                //convert the id
                for (ObjectID& obj_id : firstlayer_group.volume_ids)
                {
                    ModelVolume* currentModelVolumePtr = nullptr;
                    ModelVolumePtrs& volumes_ptr = obj->model_object()->volumes;
                    size_t volume_count = volumes_ptr.size();
                    if (obj_id.id < volume_count) {
                        currentModelVolumePtr = volumes_ptr[obj_id.id];
                        obj_id = currentModelVolumePtr->id();
                    }
                    else {
                        BOOST_LOG_TRIVIAL(error) << __FUNCTION__<< boost::format(": can not find volume_id %1% from object file %2% in firstlayer groups, volume_count %3%!")
                            %obj_id.id %object_filenames[obj_index].first %volume_count;
                        return CLI_IMPORT_CACHE_LOAD_FAILED;
                    }
                }
                firstlayer_objgroups.push_back(std::move(firstlayer_group));
            }

            count ++;
            BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": load object %1% from %2% successfully.")%count%object_filenames[obj_index].first;
        }
        catch(nlohmann::detail::parse_error &err) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__<< ": parse "<<object_filenames[obj_index].first<<" got a nlohmann::detail::parse_error, reason = " << err.what();
            return CLI_IMPORT_CACHE_LOAD_FAILED;
        }
        catch(std::exception &err) {
            BOOST_LOG_TRIVIAL(error) << __FUNCTION__<< ": load from "<<object_filenames[obj_index].first<<" got a generic exception, reason = " << err.what();
            ret = CLI_IMPORT_CACHE_LOAD_FAILED;
        }
    }

    object_jsons.clear();
    object_filenames.clear();
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__<< boost::format(": total printobject count %1%, loaded %2%, ret=%3%")%m_objects.size() %count %ret;
    return ret;
}

BoundingBoxf3 PrintInstance::get_bounding_box() const {
    return print_object->model_object()->instance_bounding_box(*model_instance, false);
}

Polygon PrintInstance::get_convex_hull_2d() {
    Polygon poly = print_object->model_object()->convex_hull_2d(model_instance->get_matrix());
    poly.douglas_peucker(scale_(print_object->print()->config().exclude_object_tolerance.value));
    return poly;
}

//BBS: instance_shift is too large because of multi-plate, apply without plate offset.
Point PrintInstance::shift_without_plate_offset() const
{
    const Print* print = print_object->print();
    const Vec3d plate_offset = print->get_plate_origin();
    return shift - Point(scaled(plate_offset.x()), scaled(plate_offset.y()));
}

PrintRegion *PrintObjectRegions::FuzzySkinPaintedRegion::parent_print_object_region(const LayerRangeRegions &layer_range) const
{
    using FuzzySkinParentType = PrintObjectRegions::FuzzySkinPaintedRegion::ParentType;

    if (this->parent_type == FuzzySkinParentType::PaintedRegion) {
        return layer_range.painted_regions[this->parent].region;
    }

    assert(this->parent_type == FuzzySkinParentType::VolumeRegion);
    return layer_range.volume_regions[this->parent].region;
}

int PrintObjectRegions::FuzzySkinPaintedRegion::parent_print_object_region_id(const LayerRangeRegions &layer_range) const
{
    return this->parent_print_object_region(layer_range)->print_object_region_id();
}

ExtrusionLayers FakeWipeTower::getTrueExtrusionLayersFromWipeTower() const
{
    ExtrusionLayers wtels;
    wtels.type = ExtrusionLayersType::WIPE_TOWER;

    //ORCA: Fallback for WipeTower2 if outer_wall is empty
    if (outer_wall.empty()) {
        auto fake_paths = getFakeExtrusionPathsFromWipeTower2();
        float current_z = 0.f;
        for (auto& layer_paths : fake_paths) {
            if (layer_paths.empty()) continue;
            ExtrusionLayer el;
            float lh = layer_paths.front().height;
            el.height = lh;
            el.bottom_z = current_z;
            el.layer = nullptr;
            el.paths = std::move(layer_paths);
            wtels.push_back(std::move(el));
            current_z += lh;
        }
        return wtels;
    }

    std::vector<float> layer_heights;
    layer_heights.reserve(outer_wall.size());
    auto pre = outer_wall.begin();
    for (auto it = outer_wall.begin(); it != outer_wall.end(); ++it) {
        if (it == outer_wall.begin())
            layer_heights.push_back(it->first);
        else {
            layer_heights.push_back(it->first - pre->first);
            ++pre;
        }
    }
    Point trans = {scale_(pos.x()), scale_(pos.y())};
    for (auto it = outer_wall.begin(); it != outer_wall.end(); ++it) {
        int            index = std::distance(outer_wall.begin(), it);
        ExtrusionLayer el;
        ExtrusionPaths paths;
        paths.reserve(it->second.size());
        for (auto &polyline : it->second) {
            ExtrusionPath path(ExtrusionRole::erWipeTower, 0.0, 0.0, layer_heights[index]);
            path.polyline = Polyline3(polyline);
            Point3 trans3(trans, 0);
            for (auto &p : path.polyline.points) p += trans3;
            paths.push_back(path);
        }
        el.paths    = std::move(paths);
        el.bottom_z = it->first - layer_heights[index];
        el.layer    = nullptr;
        wtels.push_back(el);
    }
    return wtels;
}
void WipeTowerData::construct_mesh(float width, float depth, float height, float brim_width, bool is_rib_wipe_tower, float rib_width, float rib_length,bool fillet_wall, float cone_angle)
{
    wipe_tower_mesh_data = WipeTowerMeshData{};
    float first_layer_height=0.08; //brim height
    if (width < EPSILON || depth < EPSILON || height < EPSILON) return;
    if (cone_angle > EPSILON && (!is_rib_wipe_tower || rib_length < EPSILON)) {
        // Cone tower: the base bulges past the body box; this bottom polygon feeds the
        // containment checks, so it must carry the bulge and the brim (cone not lofted).
        wipe_tower_mesh_data->real_wipe_tower_mesh = make_cube(width, depth, height);
        wipe_tower_mesh_data->bottom               = WipeTower2::cone_base_polygon(width, depth, height, cone_angle);
        auto brim_bottom                           = offset(wipe_tower_mesh_data->bottom, scaled(brim_width));
        if (!brim_bottom.empty())
            wipe_tower_mesh_data->bottom = brim_bottom.front();
        wipe_tower_mesh_data->real_brim_mesh = WipeTower::its_make_rib_brim(wipe_tower_mesh_data->bottom, first_layer_height);
    } else if (!is_rib_wipe_tower || rib_length < EPSILON) {
        wipe_tower_mesh_data->real_wipe_tower_mesh = make_cube(width, depth, height);
        wipe_tower_mesh_data->real_brim_mesh       = make_cube(width + 2 * brim_width, depth + 2 * brim_width, first_layer_height);
        wipe_tower_mesh_data->real_brim_mesh.translate({-brim_width, -brim_width, 0});
        wipe_tower_mesh_data->bottom = {scaled(Vec2f{-brim_width, -brim_width}), scaled(Vec2f{width + brim_width, -brim_width}),
                                        scaled(Vec2f{width + brim_width, depth + brim_width}), scaled(Vec2f{-brim_width, depth + brim_width})};
    } else {
        wipe_tower_mesh_data->real_wipe_tower_mesh = WipeTower::its_make_rib_tower(width, depth, height, rib_length, rib_width, fillet_wall);
        wipe_tower_mesh_data->bottom               = WipeTower::rib_section(width, depth, rib_length, rib_width, fillet_wall);
        auto brim_bottom                           = offset(wipe_tower_mesh_data->bottom, scaled(brim_width));
        if (!brim_bottom.empty())
            wipe_tower_mesh_data->bottom               = brim_bottom.front();
        wipe_tower_mesh_data->real_brim_mesh       = WipeTower::its_make_rib_brim(wipe_tower_mesh_data->bottom, first_layer_height);
        wipe_tower_mesh_data->real_wipe_tower_mesh.translate(Vec3f(rib_offset[0], rib_offset[1],0));
        wipe_tower_mesh_data->real_brim_mesh.translate(Vec3f(rib_offset[0], rib_offset[1], 0));
        wipe_tower_mesh_data->bottom.translate(scaled(Vec2f(rib_offset[0], rib_offset[1])));
    }
    //wipe_tower_mesh_data->real_wipe_tower_mesh.write_ascii("../wipe_tower_mesh.obj");
   //wipe_tower_mesh_data->real_brim_mesh.write_ascii("../wipe_tower_brim_mesh.obj");
}

} // namespace Slic3r
