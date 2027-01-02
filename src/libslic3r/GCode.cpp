#include "AdaptiveLayerMerge.hpp"
#include "ArcFitter.hpp"
#include <tuple>
#include "BoundingBox.hpp"
#include "Circle.hpp"
#include "Config.hpp"
#include "BambuFilamentIds.hpp"
#include "GCode/GCodeProcessor.hpp"
#include "Flow.hpp"
#include "GCode/ThumbnailData.hpp"
#include "GCode/PurgeTower.hpp"
#include "GCode/ToolOrdering.hpp"
#include "GCode/SpiralVase.hpp"
#include "GCode/PressureEqualizer.hpp"
#include "GCode/SmallAreaInfillFlowCompensator.hpp"
#include "GCode/SpareBlocks.hpp"
#include "GCode/CoolingBuffer.hpp"
#include "GCode/AdaptivePAProcessor.hpp"
#include "CustomGCode.hpp"
#include "GCode/TimelapsePosPicker.hpp"
#include "ExPolygon.hpp"
#include "GCode/WipePathHelpers.hpp"
#include "GCodeReader.hpp"
#include "GCodeWriter.hpp"
#include "Point.hpp"
#include "Line.hpp"
#include "ObjectID.hpp"
#include "Layer.hpp"
#include "Polygon.hpp"
#include "Polyline.hpp"
#include "PrintBase.hpp"
#include "ConnectedBodies.hpp"
#include "PrintConfig.hpp"
#include "LaneLayout.hpp"
#include "enum_bitmask.hpp"
#include "libslic3r.h"
#include "I18N.hpp"
#include "IMEXHelpers.hpp"
#include "GCode.hpp"
#include "AdaptiveLayerMerge.hpp"
#include <cstdio>
#include "Exception.hpp"
#include "LifecycleEvents.hpp"
#include "ExtrusionEntity.hpp"
#include "EdgeGrid.hpp"
#include "BeltTransform.hpp"
#include "Geometry.hpp"
#include "Geometry/ArcWelder.hpp"
#include "Geometry/ConvexHull.hpp"
#include "GCode/PrintExtents.hpp"
#include "GCode/Thumbnails.hpp"
#include "GCode/WipeTower.hpp"
#include "GCode/WipeTower2.hpp"
#include "ShortestPath.hpp"
#include "SourceDateEpoch.hpp"
#include "Surface.hpp"
#include "GCode/OrderingStrategies.hpp"
#include "Print.hpp"
#include "Utils.hpp"
#include "Memory.hpp"
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include "ClipperUtils.hpp"
#include "LocalesUtils.hpp"
#include "libslic3r/format.hpp"
#include "Time.hpp"
#include "GCode/ExtrusionProcessor.hpp"
#include "GCode/OverhangMetadata.hpp"
#include <Eigen/Geometry>
#include <Shiny/ShinyMacros.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstddef>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <cerrno>
#include <cfloat>
#include <climits>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdarg>
#include <cstdlib>
#include <chrono>
#include <ctime>
#include <iomanip>
#include <cstring>
#include <exception>
#include <functional>
#include <iostream>
#include <iterator>
#include <limits>
#include <map>
#include <math.h>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <set>
#include <optional>
#include <random>
#include <stdlib.h>
#include <string>
#include <system_error>
#include <unordered_set>
#include <type_traits>
#include <utility>
#include <string_view>
#include <sstream>

#include <regex>
#include <boost/algorithm/string.hpp>
#include <boost/algorithm/string/find.hpp>
#include <boost/algorithm/string/join.hpp>
#include <boost/foreach.hpp>
#include <boost/filesystem.hpp>
#include <boost/log/trivial.hpp>
#include <boost/beast/core/detail/base64.hpp>

#include <boost/nowide/iostream.hpp>
#include <boost/nowide/cstdio.hpp>
#include <boost/nowide/cstdlib.hpp>
#include <boost/format.hpp>

#include "SVG.hpp"

#include <tbb/concurrent_queue.h>
#include <tbb/parallel_for.h>
#include <vector>
#include "calib.hpp"
#include "libslic3r_version.h"
#include "GCode/BeltKinematics.hpp"
// Intel redesigned some TBB interface considerably when merging TBB with their oneAPI set of libraries, see GH #7332.
// We are using quite an old TBB 2017 U7. Before we update our build servers, let's use the old API, which is deprecated in up to date TBB.
#if ! defined(TBB_VERSION_MAJOR)
    #include <tbb/version.h>
#endif
#if ! defined(TBB_VERSION_MAJOR)
    static_assert(false, "TBB_VERSION_MAJOR not defined");
#endif
#if TBB_VERSION_MAJOR >= 2021
    #include <tbb/parallel_pipeline.h>
    using slic3r_tbb_filtermode = tbb::filter_mode;
#else
    #include <tbb/pipeline.h>
    using slic3r_tbb_filtermode = tbb::filter;
#endif

#include <Shiny/Shiny.h>
#include <stdio.h>


using namespace std::literals::string_view_literals;

#if 0
// Enable debugging and asserts, even in the release build.
#define DEBUG
#define _DEBUG
#undef NDEBUG
#endif

#include <assert.h>
#include "AABBTreeLines.hpp"
#include "Extruder.hpp"
#include "ExtrusionEntityCollection.hpp"
#include "FilamentMixer.hpp"
#include "Format/STEP.hpp"
#include "Model.hpp"
#include "MultiNozzleUtils.hpp"
#include "AdaptiveLayerMerge.hpp"
#include "Slicing.hpp"

namespace fs = boost::filesystem;

namespace Slic3r {

namespace {

// Follow XY commands in a generated G-code block. This deliberately handles
// only standard motion/modal commands: an opaque macro that moves the head is
// already outside the position guarantees made by GCodeWriter.
std::optional<Vec2d> emitted_xy_after_gcode(const std::string &gcode, const Vec2d &initial_xy)
{
    Vec2d position = initial_xy;
    bool  coordinate_frame_known = true;

    GCodeReader reader;
    reader.parse_buffer(gcode, [&position, &coordinate_frame_known](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const bool is_motion = line.cmd_is("G0") || line.cmd_is("G1") || line.cmd_is("G2") || line.cmd_is("G3");
        if (is_motion) {
            if (line.has_x())
                position.x() = self.relative_xyz() ? position.x() + line.x() : line.x();
            if (line.has_y())
                position.y() = self.relative_xyz() ? position.y() + line.y() : line.y();
            return;
        }

        // G92 changes the coordinate system without moving the machine, and
        // G28 moves to a firmware-defined position. Do not invent a position
        // if either command affects XY.
        if (line.cmd_is("G92")) {
            coordinate_frame_known = coordinate_frame_known && !line.has_x() && !line.has_y();
        } else if (line.cmd_is("G28")) {
            const bool homes_all = !line.has_x() && !line.has_y() && !line.has_z();
            coordinate_frame_known = coordinate_frame_known && !homes_all && !line.has_x() && !line.has_y();
        }
    });

    return coordinate_frame_known ? std::optional<Vec2d>(position) : std::nullopt;
}

// The lift for a retraction with no travel after it, as before a toolchange: a slope needs a travel, so it lifts straight up.
LiftType lift_type_in_place(ZHopType z_hop_type)
{
    return z_hop_type == ZHopType::zhtAuto || z_hop_type == ZHopType::zhtSpiral ? LiftType::SpiralLift : LiftType::NormalLift;
}

} // namespace

    //! macro used to mark string used at localization,
    //! return same string
#define L(s) (s)
#define _(s) Slic3r::I18N::translate(s)

static const float g_purge_volume_one_time = 135.f;
static const int g_max_flush_count = 4;
static const size_t g_max_label_object = 64;

// Multi-nozzle printer predicate: an extruder carries a nozzle cluster (extruder_max_nozzle_count
// entry > 1). Today only H2C profiles trip it, so every existing single- and dual-extruder printer
// is excluded and keeps its historic first-filament marker.
static bool is_multi_nozzle_printer(const FullPrintConfig &config)
{
    return std::any_of(config.extruder_max_nozzle_count.values.begin(),
                       config.extruder_max_nozzle_count.values.end(),
                       [](int v) { return v > 1; });
}

// current_hotend / next_hotend value. On a BBL printer: the real nozzle id only while the print uses a
// dynamic nozzle map (a filament moves between nozzles across layers), else -1. Multi-diameter mode is no
// exception: Bambu Studio 2.9.2 writes "M620.6 I<filament> H-1" for it and names the nozzle by its diameter
// (M620.10 H) and its id (the *_nozzle_id placeholders). Bambu firmware reads an
// explicit hotend index as a request for the Filament Track Switch and rejects the job on a printer
// without one. group_result may be null on slicing paths that don't populate it, which resolves to -1.
// Any other printer has no firmware hotend selection and gets the filament's extruder index, whatever
// its nozzle map, so existing custom G-code keeps its values.
static int hotend_id_for_gcode_placeholder(const std::shared_ptr<MultiNozzleUtils::LayeredNozzleGroupResult> &group_result,
                                           bool is_bbl_printer, int filament_id, int extruder_id, int layer_id = -1)
{
    if (!is_bbl_printer)
        return extruder_id;
    if (group_result && group_result->is_support_dynamic_nozzle_map() && filament_id >= 0)
        return group_result->get_nozzle_id(filament_id, layer_id);
    return -1;
}

// Logical nozzle id for the *_nozzle_id placeholders. Null-safe: falls back to the
// extruder id (single-nozzle equivalent) so existing printers are unaffected and we never crash.
// Orca mints its own filament ids ("OFoiVqVM") and keeps Bambu's catalog ids ("GFA00") in
// resources/printers/bambu_filament_ids.json. The network boundary translates them (BBLPrinterAgent); G-code
// read by the printer firmware, such as "M1002 set_next_filament_id", needs Bambu's as well. An id without a
// map row, or any id when the map cannot be read, is returned as it is.
static std::vector<std::string> bambu_catalog_filament_ids(const std::vector<std::string> &orca_filament_ids)
{
    static const std::unordered_map<std::string, std::string> to_bambu = [] {
        std::unordered_map<std::string, std::string> map;
        const std::string path = resources_dir() + "/printers/bambu_filament_ids.json";
        try {
            boost::nowide::ifstream file(path);
            if (file.is_open()) {
                nlohmann::json doc;
                file >> doc;
                for (const auto &[orca_filament_id, row] : doc.at("filaments").items())
                    map.emplace(orca_filament_id, row.at("bambu_id").get<std::string>());
            }
        } catch (const std::exception &e) {
            BOOST_LOG_TRIVIAL(error) << "Bambu filament id map unreadable, ids pass through untranslated: " << e.what();
            map.clear();
        }
        return map;
    }();
    std::vector<std::string> ids;
    ids.reserve(orca_filament_ids.size());
    for (const std::string &id : orca_filament_ids) {
        const auto it = to_bambu.find(id);
        ids.emplace_back(it == to_bambu.end() ? id : it->second);
    }
    return ids;
}

static int nozzle_id_for_gcode_placeholder(const std::shared_ptr<MultiNozzleUtils::LayeredNozzleGroupResult> &group_result,
                                           int filament_id, int extruder_id, int layer_id = -1)
{
    if (group_result && filament_id >= 0)
        return group_result->get_nozzle_id(filament_id, layer_id);
    return extruder_id;
}

// Init variants: the start-gcode init sites (first_non_support_hotend / initial_no_support_hotend /
// current_hotend / initial_nozzle_id / filament_start current_nozzle_id) use get_first_nozzle_for_filament
// (the nozzle a filament FIRST uses) rather than the layer-based get_nozzle_id. Same hotend-value rule
// as hotend_id_for_gcode_placeholder above; they differ from the layer-based helper only on the dynamic
// path for a filament first used after layer 0.
static int first_hotend_id_for_gcode_placeholder(const std::shared_ptr<MultiNozzleUtils::LayeredNozzleGroupResult> &group_result,
                                                 bool is_bbl_printer, int filament_id, int extruder_id)
{
    if (!is_bbl_printer)
        return extruder_id;
    if (group_result && group_result->is_support_dynamic_nozzle_map() && filament_id >= 0) {
        auto nozzle = group_result->get_first_nozzle_for_filament(filament_id);
        if (nozzle)
            return nozzle->group_id;
    }
    return -1;
}

static int first_nozzle_id_for_gcode_placeholder(const std::shared_ptr<MultiNozzleUtils::LayeredNozzleGroupResult> &group_result,
                                                 int filament_id, int extruder_id)
{
    if (group_result && filament_id >= 0) {
        auto nozzle = group_result->get_first_nozzle_for_filament(filament_id);
        if (nozzle)
            return nozzle->group_id;
    }
    return extruder_id;
}

// Nozzle diameters indexed by logical nozzle id, for the nozzle_diameter_at_nozzle_id[]
// placeholder. Empty when there is no group result.
static std::vector<double> get_nozzle_diameters_by_nozzle_id(const MultiNozzleUtils::NozzleGroupResultBase *group_result)
{
    std::vector<double> diameters;
    if (!group_result)
        return diameters;
    for (int id = 0;; ++id) {
        auto nozzle = group_result->get_nozzle_from_id(id);
        if (!nozzle)
            break;
        diameters.push_back(string_to_double_decimal_point(nozzle->diameter));
    }
    return diameters;
}

// Nozzle volume-type strings indexed by logical nozzle id, for the nozzle_volume_types[]
// placeholder. Empty when there is no group result.
static std::vector<std::string> get_nozzle_volume_types_by_nozzle_id(const MultiNozzleUtils::NozzleGroupResultBase *group_result)
{
    std::vector<std::string> volume_types;
    if (!group_result)
        return volume_types;

    int max_nozzle_id = -1;
    for (unsigned int filament_id : group_result->get_used_filaments()) {
        for (const auto &nozzle : group_result->get_nozzles_for_filament(filament_id)) {
            if (nozzle.group_id > max_nozzle_id)
                max_nozzle_id = nozzle.group_id;
        }
    }
    if (max_nozzle_id < 0)
        max_nozzle_id = 0;

    volume_types.resize(max_nozzle_id + 1, get_nozzle_volume_type_string(NozzleVolumeType::nvtStandard));
    for (int id = 0; id <= max_nozzle_id; ++id) {
        auto nozzle = group_result->get_nozzle_from_id(id);
        if (nozzle)
            volume_types[id] = get_nozzle_volume_type_string(nozzle->volume_type);
    }
    return volume_types;
}

Vec2d travel_point_1;
Vec2d travel_point_2;
Vec2d travel_point_3;
static std::vector<Vec2d> get_path_of_change_filament(const Print& print)
{
    // give safe value in case there is no start_end_points in config
    std::vector<Vec2d> out_points;
    out_points.emplace_back(Vec2d(54, 0));
    out_points.emplace_back(Vec2d(54, 0));
    out_points.emplace_back(Vec2d(54, 245));

    // get the start_end_points from config (20, -3) (54, 245)
    Pointfs points = print.config().start_end_points.values;
    if (points.size() != 2)
        return out_points;

    Vec2d start_point  = points[0];
    Vec2d end_point    = points[1];

    // the cutter area size(18, 28)
    Pointfs excluse_area = print.config().bed_exclude_area.values;
    if (excluse_area.size() != 4)
        return out_points;

    double cutter_area_x = excluse_area[2].x() + 2;
    double cutter_area_y = excluse_area[2].y() + 2;

    double start_x_position = start_point.x();
    double end_x_position   = end_point.x();
    double end_y_position   = end_point.y();

    bool can_travel_form_left = true;

    // step 1: get the x-range intervals of all objects
    std::vector<std::pair<double, double>> object_intervals;
    for (PrintObject *print_object : print.objects()) {
        const PrintInstances &print_instances = print_object->instances();
        BoundingBoxf3 bounding_box = print_instances[0].model_instance->get_object()->bounding_box_exact();

        if (bounding_box.min.x() < start_x_position && bounding_box.min.y() < cutter_area_y)
            can_travel_form_left = false;

        std::pair<double, double> object_scope = std::make_pair(bounding_box.min.x() - 2, bounding_box.max.x() + 2);
        if (object_intervals.empty())
            object_intervals.push_back(object_scope);
        else {
            std::vector<std::pair<double, double>> new_object_intervals;
            bool intervals_intersect = false;
            std::pair<double, double>              new_merged_scope;
            for (auto object_interval : object_intervals) {
                if (object_interval.second >= object_scope.first && object_interval.first <= object_scope.second) {
                    if (intervals_intersect) {
                        new_merged_scope = std::make_pair(std::min(object_interval.first, new_merged_scope.first), std::max(object_interval.second, new_merged_scope.second));
                    } else { // it is the first intersection
                        new_merged_scope = std::make_pair(std::min(object_interval.first, object_scope.first), std::max(object_interval.second, object_scope.second));
                    }
                    intervals_intersect = true;
                } else {
                    new_object_intervals.push_back(object_interval);
                }
            }

            if (intervals_intersect) {
                new_object_intervals.push_back(new_merged_scope);
                object_intervals = new_object_intervals;
            } else
                object_intervals.push_back(object_scope);
        }
    }

    // step 2: get the available x-range
    std::sort(object_intervals.begin(), object_intervals.end(),
              [](const std::pair<double, double> &left, const std::pair<double, double> &right) {
            return left.first < right.first;
    });
    std::vector<std::pair<double, double>> available_intervals;
    double                                 start_position = 0;
    for (auto object_interval : object_intervals) {
        if (object_interval.first > start_position)
            available_intervals.push_back(std::make_pair(start_position, object_interval.first));
        start_position = object_interval.second;
    }
    available_intervals.push_back(std::make_pair(start_position, 255));

    // step 3: get the nearest path
    double new_path     = 255;
    for (auto available_interval : available_intervals) {
        if (available_interval.first > end_x_position) {
            double distance = available_interval.first - end_x_position;
            new_path        = abs(end_x_position - new_path) < distance ? new_path : available_interval.first;
            break;
        } else {
            if (available_interval.second >= end_x_position) {
                new_path = end_x_position;
                break;
            } else if (!can_travel_form_left && available_interval.second < start_x_position) {
                continue;
            } else {
                new_path     = available_interval.second;
            }
        }
    }

    // step 4: generate path points  (new_path == start_x_position means not need to change path)
    Vec2d out_point_1;
    Vec2d out_point_2;
    Vec2d out_point_3;
    if (new_path < start_x_position) {
        out_point_1 = Vec2d(start_x_position, cutter_area_y);
        out_point_2 = Vec2d(new_path, cutter_area_y);
        out_point_3 = Vec2d(new_path, end_y_position);
    } else {
        out_point_1 = Vec2d(new_path, 0);
        out_point_2 = Vec2d(new_path, 0);
        out_point_3 = Vec2d(new_path, end_y_position);
    }

    out_points.clear();
    out_points.emplace_back(out_point_1);
    out_points.emplace_back(out_point_2);
    out_points.emplace_back(out_point_3);

    return out_points;
}

// Only add a newline in case the current G-code does not end with a newline.
    static inline void check_add_eol(std::string& gcode)
    {
        if (!gcode.empty() && gcode.back() != '\n')
            gcode += '\n';
    }


    // Return true if tch_prefix is found in custom_gcode
    static bool custom_gcode_changes_tool(const std::string& custom_gcode, const std::string& tch_prefix, unsigned next_extruder)
    {
        bool ok = false;
        size_t from_pos = 0;
        size_t pos = 0;
        while ((pos = custom_gcode.find(tch_prefix, from_pos)) != std::string::npos) {
            if (pos + 1 == custom_gcode.size())
                break;
            from_pos = pos + 1;
            // only whitespace is allowed before the command
            while (--pos < custom_gcode.size() && custom_gcode[pos] != '\n') {
                if (!std::isspace(custom_gcode[pos]))
                    goto NEXT;
            }
            {
                // we should also check that the extruder changes to what was expected
                std::istringstream ss(custom_gcode.substr(from_pos, std::string::npos));
                unsigned num = 0;
                if (ss >> num)
                    ok = (num == next_extruder);
            }
        NEXT:;
        }
        return ok;
    }

    std::string OozePrevention::pre_toolchange(GCode& gcodegen)
    {
        unsigned int extruder_id = gcodegen.writer().filament()->id();

        // Check if this tool will ever be used again in this print.
        bool is_last_use = false;
        if (gcodegen.m_print != nullptr && !gcodegen.m_print->tool_ordering().empty()) {
            coordf_t current_z        = gcodegen.layer() ? gcodegen.layer()->print_z : gcodegen.writer().get_position().z();
            const auto& tool_ordering = gcodegen.m_print->tool_ordering();
            const auto& cfg           = gcodegen.config();
            // Filaments that one toolhead changes between share its heater.
            const bool              per_toolhead = gcodegen.m_print->flushes_per_toolhead();
            const std::vector<int> &filament_map = cfg.filament_map.values;
            auto heater_of = [&](unsigned int filament_id) {
                return per_toolhead && filament_id < filament_map.size() ? filament_map[filament_id] - 1 :
                                                                           imex_physical_heater_for(cfg.is_imex.value, cfg.physical_extruder_map, int(filament_id));
            };
            const int heater          = heater_of(extruder_id);
            is_last_use               = tool_ordering.is_last_extrusion_layer(current_z, extruder_id);
            for (unsigned int f : tool_ordering.all_extruders())
                if (is_last_use && heater_of(f) == heater)
                    is_last_use = tool_ordering.is_last_extrusion_layer(current_z, f);
        }

        int temp = 0;
        if (!is_last_use) {
            const auto& filament_idle_temp = gcodegen.config().idle_temperature;
            if (filament_idle_temp.get_at(extruder_id) == 0) {
                if (gcodegen.config().standby_temperature_delta.value == 0)
                    return std::string();
                temp = this->_get_temp(gcodegen) + gcodegen.config().standby_temperature_delta.value;
            } else {
                temp = filament_idle_temp.get_at(extruder_id);
            }
        }

        std::string gcode = gcodegen.writer().set_temperature(temp, false, extruder_id);
        gcode.pop_back();
        gcode += " ;cooldown\n"; // this is a marker for GCodeProcessor, so it can supress the commands when needed
        return gcode;
    }

    std::string OozePrevention::post_toolchange(GCode& gcodegen)
    {
        return (gcodegen.config().standby_temperature_delta.value != 0) ?
            gcodegen.writer().set_temperature(this->_get_temp(gcodegen), true, gcodegen.writer().filament()->id()) :
            std::string();
    }

    int OozePrevention::_get_temp(const GCode &gcodegen) const
    {
        // Resolve the filament's per-variant config column (equals its id on static prints).
        size_t fi = gcodegen.get_filament_config_index((int)gcodegen.writer().filament()->id());
        // First layer temperature should be used when on the first layer (obviously) and when
        // "other layers" is set to zero (which means it should not be used).
        return (gcodegen.layer() == nullptr || gcodegen.layer()->is_first_printed_layer()
             || gcodegen.config().nozzle_temperature.get_at(fi) == 0)
            ? gcodegen.config().nozzle_temperature_initial_layer.get_at(fi)
            : gcodegen.config().nozzle_temperature.get_at(fi);
    }
    
    // Orca:
    // Function to calculate the excess retraction length that should be retracted either before or after wiping
    // in order for the wipe operation to respect the filament retraction speed
    Wipe::RetractionValues Wipe::calculateWipeRetractionLengths(GCode& gcodegen, bool toolchange) {
        auto& writer = gcodegen.writer();
        auto& config = gcodegen.config();
        auto extruder = writer.filament();
        auto last_pos = gcodegen.last_pos();
        
        // Declare & initialize retraction lengths
        double retraction_length_remaining = 0,
            retraction_length_before_wipe = 0,
            retraction_length_during_wipe = 0,
            retraction_length_after_wipe = 0;
        
        // Initialise the remaining retraction amount with the full retraction amount.
        retraction_length_remaining = toolchange ? 
            extruder->retract_length_toolchange() : extruder->retraction_length();
        
        // Nothing to retract - return early
        if (retraction_length_remaining <= EPSILON)
            return { 0.f, 0.f, 0.f };
        
        // Calculate retraction before and after wipe distances from the user setting. 
        // Keep adding to the for retraction before wipe variable any excess retraction 
        // needed to be performed before the wipe.
        retraction_length_before_wipe = retraction_length_remaining * extruder->retract_before_wipe();
        retraction_length_after_wipe = retraction_length_remaining * extruder->retract_after_wipe();

        // Subtract it from the remaining retraction length
        retraction_length_remaining -= retraction_length_before_wipe + retraction_length_after_wipe;

        // All of the retraction is to be done before the wipe
        if (retraction_length_remaining <= EPSILON) 
            return { retraction_length_before_wipe, 0., retraction_length_after_wipe };

        // Rack printers follow Bambu Studio 2.9.2: 95 % of what is left is retracted along the wipe, however
        // short the wipe path is, and the rest after it.
        if (config.handle_hotend_as_extruder.value && !toolchange)
            return { retraction_length_before_wipe, retraction_length_remaining * 0.95, retraction_length_after_wipe };
        
        // Calculate wipe speed
        // Orca: resolve the travel_speed slot via the Print-side per-layer resolver; the writer's
        // per-layer synced config would yield the same index.
        double wipe_speed = config.role_based_wipe_speed ? writer.get_current_speed() / 60.0 : config.get_abs_value("wipe_speed", gcodegen.config().travel_speed.get_at(gcodegen.get_nozzle_config_index(gcodegen.writer().filament()->id())));
        wipe_speed = std::max(wipe_speed, 10.0);

        // Process wipe path & calculate wipe path length
        double wipe_dist = scale_(config.wipe_distance.get_at(extruder->config_index()));
        Polyline wipe_path = {last_pos};
        wipe_path.append(this->path.points.begin() + 1, this->path.points.end());
        double wipe_path_length = std::min(wipe_path.length(), wipe_dist);

        // Calculate the maximum retraction amount during wipe
        retraction_length_during_wipe = config.retraction_speed.get_at(extruder->config_index()) *
            unscale_(wipe_path_length) / wipe_speed;

        // If the maximum retraction amount during wipe is too small,
        // disable wipe-time retraction and leave any remaining retract amount
        // to the subsequent standard retract flow.
        if (retraction_length_during_wipe <= EPSILON) 
            return { retraction_length_before_wipe, 0., retraction_length_after_wipe };
        
        // If the maximum retraction amount during wipe is greater than any remaining retraction length
        // return the remaining retraction length to be retracted during the wipe
        if (retraction_length_during_wipe - retraction_length_remaining > EPSILON) 
            return { retraction_length_before_wipe, retraction_length_remaining, retraction_length_after_wipe };
        
        // We will always proceed with incrementing the retraction amount before wiping with the difference
        // and return the maximum allowed wipe amount to be retracted during the wipe move
        retraction_length_before_wipe += retraction_length_remaining - retraction_length_during_wipe;

        return { retraction_length_before_wipe, retraction_length_during_wipe, retraction_length_after_wipe };
    }

    std::string transform_gcode(const std::string &gcode, Vec2f pos, const Vec2f &translation, float angle)
    {
        Vec2f              extruder_offset(0, 0);
        std::istringstream gcode_str(gcode);
        std::string        gcode_out;
        std::string        line;
        Vec2f              transformed_pos = pos;
        Vec2f              old_pos(-1000.1f, -1000.1f);

        while (gcode_str) {
            std::getline(gcode_str, line); // we read the gcode line by line

            if (line.find("G1 ") == 0) {
                bool never_skip = false;
                auto it         = line.find(WipeTower::never_skip_tag());
                if (it != std::string::npos) {
                    // remove the tag and remember we saw it
                    never_skip = true;
                    line.erase(it, it + WipeTower::never_skip_tag().size());
                }
                std::ostringstream line_out;
                std::istringstream line_str(line);
                line_str >> std::noskipws; // don't skip whitespace
                char ch = 0;
                while (line_str >> ch) {
                    if (ch == 'X' || ch == 'Y')
                        line_str >> (ch == 'X' ? pos.x() : pos.y());
                    else
                        line_out << ch;
                }

                transformed_pos = Eigen::Rotation2Df(angle) * pos + translation;

                if (transformed_pos != old_pos || never_skip) {
                    line = line_out.str();
                    std::ostringstream oss;
                    oss << std::fixed << std::setprecision(3) << "G1 ";
                    if (transformed_pos.x() != old_pos.x() || never_skip) oss << " X" << transformed_pos.x() - extruder_offset.x();
                    if (transformed_pos.y() != old_pos.y() || never_skip) oss << " Y" << transformed_pos.y() - extruder_offset.y();
                    oss << " ";
                    line.replace(line.find("G1 "), 3, oss.str());
                    old_pos = transformed_pos;
                }
            }

            gcode_out += line + "\n";
        }
        return gcode_out;
    }

    float get_wipe_avoid_pos_x(const Vec2f &wt_min, const Vec2f &wt_max, float offset)
    {
        float left = 100, right = 250;
        float default_value = 110.f;
        float a = 0.f, b = 0.f;
        a = wt_max.x() + offset;
        b = wt_min.x() - offset;
        if (a > left && a < right) return a;
        if (b > left && b < right) return b;
        return default_value;
    }

    // Orca: rebuild the stored wipe path while preserving Polyline's boundary deduplication.
    void Wipe::update_path(const ExtrusionPaths &paths, bool reverse)
    {
        reset_path();
        for (const ExtrusionPath& extrusion_path : paths)
            path.append(extrusion_path.polyline.to_polyline());
        if (reverse)
            path.reverse();
    }

    std::string Wipe::wipe(GCode& gcodegen,double length, bool toolchange, bool is_last)
    {
        std::string gcode;

        /*  Reduce feedrate a bit; travel speed is often too high to move on existing material.
            Too fast = ripping of existing material; too slow = short wipe path, thus more blob.  */
        // Orca: resolve the travel_speed slot via the Print-side per-layer resolver; the writer's
        // per-layer synced config would yield the same index.
        double _wipe_speed = gcodegen.config().get_abs_value("wipe_speed", gcodegen.config().travel_speed.get_at(gcodegen.get_nozzle_config_index(gcodegen.writer().filament()->id())));// gcodegen.writer().config.travel_speed.value * 0.8;
        if(gcodegen.config().role_based_wipe_speed)
            _wipe_speed = gcodegen.writer().get_current_speed() / 60.0;
        if(_wipe_speed < 10)
            _wipe_speed = 10;


        //SoftFever: allow 100% retract before wipe
        if (length >= 0)
        {
            /*  Calculate how long we need to travel in order to consume the required
                amount of retraction. In other words, how far do we move in XY at wipe_speed
                for the time needed to consume retraction_length at retraction_speed?  */
            // BBS
            double wipe_dist = scale_(gcodegen.config().wipe_distance.get_at(gcodegen.get_filament_config_index((int)gcodegen.writer().filament()->id())));

            // Replace the stored first point with the actual nozzle position,
            // including any loop clipping or Wipe on loop move.
            Polyline wipe_path;
            wipe_path.append(gcodegen.last_pos());
            wipe_path.append(
                this->path.points.begin() + 1,
                this->path.points.end()
            );

            wipe_path.clip_end(wipe_path.length() - wipe_dist);

            // subdivide the retraction in segments
            if (!wipe_path.empty()) {
                // BBS. Handle short path case.
                if (wipe_path.length() < wipe_dist) {
                    wipe_dist = wipe_path.length();
                    //BBS: avoid to divide 0
                    wipe_dist = wipe_dist < EPSILON ? EPSILON : wipe_dist;
                }

                // add tag for processor
                gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Start, gcodegen.writer().is_bbl_printers()) + "\n";
                //BBS: don't need to enable cooling makers when this is the last wipe. Because no more cooling layer will clean this "_WIPE"
                //Softfever:
                std::string cooling_mark = "";
                if (gcodegen.enable_cooling_markers() && !is_last)
                    cooling_mark = /*gcodegen.config().role_based_wipe_speed ? ";_EXTERNAL_PERIMETER" : */";_WIPE";

                // Orca: set speed once because wipe_speed is constant for all segments.
                gcode += gcodegen.writer().set_speed(_wipe_speed * 60, "", cooling_mark);
                // Rack printers follow Bambu Studio 2.9.2: the wipe is an extrusion move at the acceleration the
                // last extrusion left behind (the default one, or the first layer's), not at the travel acceleration.
                if (gcodegen.config().handle_hotend_as_extruder.value && !toolchange) {
                    const size_t nozzle       = gcodegen.get_nozzle_config_index(gcodegen.writer().filament()->id());
                    const double default_acc  = gcodegen.config().default_acceleration.get_at(nozzle);
                    const double first_acc    = gcodegen.config().initial_layer_acceleration.get_at(nozzle);
                    if (default_acc > 0)
                        gcode += gcodegen.writer().set_print_acceleration((unsigned int) floor(
                            (gcodegen.on_first_layer() && first_acc > 0 ? first_acc : default_acc) + 0.5));
                }
                for (const Line& line : wipe_path.lines()) {
                    double segment_length = line.length();
                    double dE = length * (segment_length / wipe_dist);
                    gcode += gcodegen.writer().extrude_to_xy(
                        gcodegen.point_to_gcode(line.b),
                        -dE,
                        "wipe and retract"
                    );
                }
                // add tag for processor
                gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_End, gcodegen.writer().is_bbl_printers()) + "\n";
                gcodegen.set_last_pos(wipe_path.points.back());
            }

            // prevent wiping again on same path
            this->reset_path();
        }

        return gcode;
    }

    static inline Point wipe_tower_point_to_object_point(GCode& gcodegen, const Vec2f& wipe_tower_pt)
    {
        return Point(scale_(wipe_tower_pt.x() - gcodegen.origin()(0)), scale_(wipe_tower_pt.y() - gcodegen.origin()(1)));
    }

    // set volumetric speed of outer wall ,ignore per obejct & region ,just use default setting
    // filament_variant_idx selects the per-variant column of filament_max_volumetric_speed
    // (equals filament_id unless a per-layer nozzle grouping expanded the filament arrays).
    static float get_outer_wall_volumetric_speed(const FullPrintConfig& config, const Print& print, int filament_id, int filament_variant_idx, int extruder_id) {
        float outer_wall_volumetric_speed = 0;
        float filament_max_volumetric_speed = config.filament_max_volumetric_speed.get_at(filament_variant_idx);
        const bool calibrating = print.calib_mode() != CalibMode::Calib_None;
        // Orca: the outer wall is also limited by the max external volumetric speed.
        float max_volumetric_speed = filament_max_volumetric_speed;
        if (const float max_external = float(config.filament_max_external_volumetric_speed.get_at(filament_variant_idx)); max_external > 0 && !calibrating)
            max_volumetric_speed = std::min(max_volumetric_speed, max_external);
        if (config.enable_volumetric_speeds && !calibrating)
            return std::min(float(print.default_region_config().outer_wall_volumetric_flow.get_at(extruder_id).get_abs_value(filament_max_volumetric_speed)),
                            max_volumetric_speed);
        const double filament_diameter = config.filament_diameter.get_at(filament_id);
        float outer_wall_line_width = print.default_region_config().get_abs_value("outer_wall_line_width", filament_diameter);
        if (outer_wall_line_width == 0.0) {
            float default_line_width = print.default_object_config().get_abs_value("line_width", filament_diameter);
            outer_wall_line_width = default_line_width == 0.0 ? filament_diameter : default_line_width;
        }
        float  nozzle_diameter = float(config.nozzle_diameter.get_at(extruder_id));
        double layer_height    = config.layer_height.value;
        if (multi_nozzle_diameter_mode_enabled(print.full_print_config())) {
            // Multi-diameter: the wall of this filament is as wide as its mapped nozzle makes it, and as tall
            // as that nozzle's band of fine-grid layers.
            const float preset_nozzle = float(primary_nozzle_diameter(print.full_print_config()));
            nozzle_diameter = nozzle_diameter_for_filament(print.config(), unsigned(filament_id + 1));
            outer_wall_line_width = float(Flow::extrusion_width_for_nozzle(print.default_region_config().outer_wall_line_width, preset_nozzle, nozzle_diameter, true));
            if (outer_wall_line_width == 0.0f)
                outer_wall_line_width = float(Flow::extrusion_width_for_nozzle(print.default_object_config().line_width, preset_nozzle, nozzle_diameter, true));
            if (outer_wall_line_width == 0.0f)
                outer_wall_line_width = Flow::auto_extrusion_width(frExternalPerimeter, nozzle_diameter);
            const double grid_step = layer_height / double(std::max(1, layer_grid_subdivision(print.full_print_config())));
            layer_height = grid_step * double(adaptive_layer_band_size(nozzle_diameter, layer_grid_nozzle_diameter(print.full_print_config()), grid_step));
        }
        Flow outer_wall_flow = Flow(outer_wall_line_width, float(layer_height), nozzle_diameter);
        float outer_wall_speed = print.default_region_config().outer_wall_speed.get_at(extruder_id);
        outer_wall_volumetric_speed = outer_wall_speed * outer_wall_flow.mm3_per_mm();
        if (outer_wall_volumetric_speed > max_volumetric_speed)
            outer_wall_volumetric_speed = max_volumetric_speed;
        return outer_wall_volumetric_speed;
    }


    // Parse the custom G-code, try to find mcode_set_temp_dont_wait and mcode_set_temp_and_wait or optionally G10 with temperature inside the custom G-code.
    // Returns true if one of the temp commands are found, and try to parse the target temperature value into temp_out.
    static bool custom_gcode_sets_temperature(const std::string &gcode, const int mcode_set_temp_dont_wait, const int mcode_set_temp_and_wait, const bool include_g10, int &temp_out)
    {
        temp_out = -1;
        if (gcode.empty())
            return false;

        const char *ptr = gcode.data();
        bool temp_set_by_gcode = false;
        while (*ptr != 0) {
            // Skip whitespaces.
            for (; *ptr == ' ' || *ptr == '\t'; ++ ptr);
            if (*ptr == 'M' || // Line starts with 'M'. It is a machine command.
                (*ptr == 'G' && include_g10)) { // Only check for G10 if requested
                bool is_gcode = *ptr == 'G';
                ++ ptr;
                // Parse the M or G code value.
                char *endptr = nullptr;
                int mgcode = int(strtol(ptr, &endptr, 10));
                if (endptr != nullptr && endptr != ptr &&
                    is_gcode ?
                    // G10 found
                    mgcode == 10 :
                    // M104/M109 or M140/M190 found.
                    (mgcode == mcode_set_temp_dont_wait || mgcode == mcode_set_temp_and_wait)) {
                    ptr = endptr;
                    if (! is_gcode)
                        // Let the caller know that the custom M-code sets the temperature.
                        temp_set_by_gcode = true;
                    // Now try to parse the temperature value.
                    // While not at the end of the line:
                    while (strchr(";\r\n\0", *ptr) == nullptr) {
                        // Skip whitespaces.
                        for (; *ptr == ' ' || *ptr == '\t'; ++ ptr);
                        if (*ptr == 'S') {
                            // Skip whitespaces.
                            for (++ ptr; *ptr == ' ' || *ptr == '\t'; ++ ptr);
                            // Parse an int.
                            endptr = nullptr;
                            long temp_parsed = strtol(ptr, &endptr, 10);
                            if (endptr > ptr) {
                                ptr = endptr;
                                temp_out = temp_parsed;
                                // Let the caller know that the custom G-code sets the temperature
                                // Only do this after successfully parsing temperature since G10
                                // can be used for other reasons
                                temp_set_by_gcode = true;
                            }
                        } else {
                            // Skip this word.
                            for (; strchr(" \t;\r\n\0", *ptr) == nullptr; ++ ptr);
                        }
                    }
                }
            }
            // Skip the rest of the line.
            for (; *ptr != 0 && *ptr != '\r' && *ptr != '\n'; ++ ptr);
            // Skip the end of line indicators.
            for (; *ptr == '\r' || *ptr == '\n'; ++ ptr);
        }
        return temp_set_by_gcode;
    }

    struct CustomGCodeMotionStateChanges
    {
        bool acceleration = false;
        bool jerk         = false;
    };

    static bool custom_gcode_line_has_xy_parameter(const std::string &raw)
    {
        const size_t comment_pos = raw.find(';');
        const std::string_view code(raw.data(), comment_pos == std::string::npos ? raw.size() : comment_pos);
        return code.find_first_of("XxYy") != std::string_view::npos;
    }

    static CustomGCodeMotionStateChanges custom_gcode_motion_state_changes(const std::string &gcode)
    {
        CustomGCodeMotionStateChanges changes;
        GCodeReader parser;
        parser.parse_buffer(gcode, [&changes](GCodeReader &parser, const GCodeReader::GCodeLine &line) {
            const std::string_view cmd = line.cmd();
            if (ascii_iequals(cmd, "M204") || ascii_iequals(cmd, "M201") ||
                ascii_iequals(cmd, "M202"))
                changes.acceleration = true;
            else if ((ascii_iequals(cmd, "M205") || ascii_iequals(cmd, "M207") || ascii_iequals(cmd, "M566")) &&
                     custom_gcode_line_has_xy_parameter(line.raw()))
                changes.jerk = true;
            else if (ascii_iequals(cmd, "SET_VELOCITY_LIMIT")) {
                changes.acceleration |= boost::icontains(line.raw(), "ACCEL=");
                changes.jerk         |= boost::icontains(line.raw(), "SQUARE_CORNER_VELOCITY=");
            }

            if (changes.acceleration && changes.jerk)
                parser.quit_parsing();
        });
        return changes;
    }

    // Clearance the tower-approach router keeps around the tower: the avoid box is
    // inflated by this much before routing, and the inflated corners must stay on the
    // bed for a route to be generated at all.
    static constexpr float wipe_tower_routing_clearance = 2.f;

    // BBS
    // start_pos refers to the last position before the wipe_tower.
    // end_pos refers to the wipe tower's start_pos.
    // using the print coordinate system
    Polyline WipeTowerIntegration::generate_path_to_wipe_tower(const Point& start_pos,const Point &end_pos , const BoundingBox& avoid_polygon , const Polygons& bed_polygons) const
    {
        Polyline    res;
        coord_t         alpha = scaled(wipe_tower_routing_clearance); // offset distance
        BoundingBox avoid_polygon_inner = avoid_polygon;
        avoid_polygon_inner.offset(alpha);
        coord_t width = avoid_polygon_inner.max[0] - avoid_polygon_inner.min[0];
        Vec2f v(1, 0);                                                      // the first print direction of end_pos.
        if (abs(end_pos[0] - avoid_polygon_inner.min[0]) < width / 2) v = -v; // judge whether the wipe tower's infill goes to the left or right.
        // Judge whether the avoid_polygon_inner is outside the bed. The real printable
        // outline is tested (not its bounding box), so on circular/custom beds corners
        // hanging off the bed are rejected.
        // If so, do nothing and just go directly to the end_pos.
        Points avoid_points  = avoid_polygon_inner.polygon().points;
        const bool is_bbx_in_bed = std::all_of(avoid_points.begin(), avoid_points.end(),
            [&bed_polygons](const Point &pt) { return contains(bed_polygons, pt, /*border_result=*/false); });
        if (!is_bbx_in_bed) {
            res.points.push_back(end_pos);
            return res;
        }
        // Ray-Line Segment Intersection
        auto ray_intersetion_line = [](const Vec2d &a, const Vec2d &v1, const Vec2d &b, const Vec2d &c) -> std::pair<bool, Point> {
            const Vec2d v2    = c - b;
            double      denom = cross2(v1, v2);
            if (fabs(denom) < EPSILON) return {false, Point(0, 0)};
            const Vec2d v12    = (a - b);
            double      nume_a = cross2(v2, v12);
            double      nume_b = cross2(v1, v12);
            double      t1     = nume_a / denom;
            double      t2     = nume_b / denom;
            if (t1 >= 0 && t2 >= 0 && t2 <= 1.) {
                // Get the intersection point.
                Vec2d res = a + t1 * v1;
                return std::pair<bool, Point>(true, scaled(res));
            }
            return std::pair<bool, Point>(false, {0, 0});
        };
        struct Inter_info
        {
            int   inter_idx0 = -1;
            Point inter_p;
        };
        auto calc_path_len = [](Points &points, Inter_info &beg_info, Inter_info &end_info, bool is_add) -> std::pair<std::vector<Point>, double> {
            int                beg = is_add ? (beg_info.inter_idx0 + 1) % points.size() : beg_info.inter_idx0;
            int                end = is_add ? end_info.inter_idx0 : (end_info.inter_idx0 + 1) % points.size();
            int                i   = beg;
            double             len = 0;
            std::vector<Point> path;
            path.push_back(beg_info.inter_p);
            len += (unscale(beg_info.inter_p) - unscale(points[beg])).squaredNorm();
            while (i != end) {
                int  ni = is_add ? (i + 1) % points.size() : (i - 1 + points.size()) % points.size();
                auto a  = unscale(points[i]);
                auto b  = unscale(points[ni]);
                len += (a - b).squaredNorm();
                path.push_back(points[i]);
                i = ni;
            }
            path.push_back(points[end]);
            path.push_back(end_info.inter_p);
            len += (unscale(end_info.inter_p) - unscale(points[end])).squaredNorm();
            return {path, len};
        };
        // calculate the intersection point of end_pos along vector v with the avoid_polygon.
        // store in inter_info.
        // represent this intersection by 'p'.
        Inter_info inter_info;
        for (size_t i = 0; i < avoid_points.size(); i++) {
            const auto &a                  = avoid_points[i];
            const auto &b                  = avoid_points[(i + 1) % avoid_points.size()];
            auto [is_inter, inter_p] = ray_intersetion_line(unscale(end_pos), v.cast<double>(), unscale(a), unscale(b));
            if (is_inter) {
                inter_info.inter_idx0 = i;
                inter_info.inter_p    = inter_p;
                break;
            }
        }
        if (inter_info.inter_idx0 == -1) {
            res.points.push_back(end_pos);
            return res;
        }
        // calculate the other intersection of start_to_p with the avoid_polygon.
        // represent this intersection by 'p_'.
        Inter_info inter_info2;
        Linef      start_to_p(unscale(start_pos), unscale(inter_info.inter_p));
        for (size_t i = 0; i < avoid_points.size(); i++) {
            if (i == inter_info.inter_idx0) continue;
            Vec2d a = unscale(avoid_points[i]);
            Vec2d b = unscale(avoid_points[(i + 1) % avoid_points.size()]);
            Linef tower_edge(a, b);
            Vec2d inter;
            if (line_alg::intersection(start_to_p, tower_edge, &inter)) {
                inter_info2.inter_p    = scaled(inter);
                inter_info2.inter_idx0 = i;
                break;
            }
        }
        // if p_ does not exist, go directly to p.
        // else p travels along the shorter path on the wipe_tower_offset_polygon to p_
        if (inter_info2.inter_idx0 == -1) {
            res.points.push_back(inter_info.inter_p);
        } else {
            std::vector<Point> path;
            auto [path1, len1] = calc_path_len(avoid_points, inter_info2, inter_info, true);
            auto [path2, len2] = calc_path_len(avoid_points, inter_info2, inter_info, false);
            path               = len1 < len2 ? path1 : path2;
            for (size_t i = 0; i < path.size(); i++) {
                res.points.push_back(path[i]);
            }
        }
        res.points.push_back(end_pos);
        return res;
    }

    // Type2 tower-local point -> bed frame. The rib-wall offset is tower-local, so it
    // rotates with the tower (unlike the BBL tower in append_tcr, which never rotates).
    Vec2f WipeTowerIntegration::transform_wt2_pt(const Vec2f &pt) const
    {
        const float alpha = m_wipe_tower_rotation / 180.f * float(M_PI);
        return Eigen::Rotation2Df(alpha) * (pt + m_rib_offset) + m_wipe_tower_pos;
    }

    // Bed outline the tower-approach router plans against, in object coordinates. The real
    // outline is returned, not its bounding box, so the router's containment tests fail off
    // the bed on circular/custom shapes; the multi-nozzle narrowing lives in the accessor.
    Polygons WipeTowerIntegration::shared_printable_area(GCode &gcodegen) const
    {
        // The frame change is a pure translation, so transform the origin once.
        const Point offset = wipe_tower_point_to_object_point(gcodegen, Vec2f(m_plate_origin(0), m_plate_origin(1)));
        Polygons    bed_polygons = gcodegen.m_print->get_extruder_shared_printable_polygon();
        for (Polygon &poly : bed_polygons)
            poly.translate(offset);
        return bed_polygons;
    }

    // With skip points enabled the Type2 tower wall has an opening at each toolchange's
    // entry (tcr.start_pos): route the approach around the tower's bounding box so the
    // nozzle enters through that opening instead of dragging across the printed wall
    // (append_tcr parity). Emits only the waypoints leading up to the opening — the
    // caller still travels to start_wipe_pos itself. Returns an empty string when the
    // gap wall is off (option off or cone wall) or the approach already starts inside
    // the tower: such hops never cross the wall and must stay direct.
    std::string WipeTowerIntegration::travel_to_tower_gap(GCode &gcodegen, const Point &route_start, const Point &start_wipe_pos) const
    {
        if (!WipeTower2::use_gap_wall(gcodegen.m_config))
            return {};
        const Vec2f plate_origin_2d(m_plate_origin(0), m_plate_origin(1));
        // Transform tower-local corners exactly like the tcr points; a rotated tower gets a
        // conservative axis-aligned envelope from the result.
        auto tower_polygon = [&](const BoundingBoxf &bbx) {
            Polygon poly = scaled(bbx).polygon();
            for (Point &p : poly.points)
                p = wipe_tower_point_to_object_point(gcodegen, transform_wt2_pt(unscale(p).cast<float>()) + plate_origin_2d);
            return poly;
        };
        // The avoid envelope covers the first-layer brim (and rib flare), which a travel may
        // cross freely: early-out only when the approach already starts over the tower body
        // itself, so a start between the wall and the brim edge still gets routed in through
        // the wall opening. Test the rotated polygon, not its bounding box — at angles off the
        // axes the box's corner triangles cover most of the brim ring.
        const float body_width = gcodegen.m_config.wipe_tower_wall_type.value == WipeTowerWallType::wtwRib ? m_wipe_tower_depth : m_right;
        if (tower_polygon(BoundingBoxf(Vec2d(0., 0.), Vec2d(body_width, m_wipe_tower_depth))).contains(route_start))
            return {};

        const Polygons bed       = shared_printable_area(gcodegen);
        BoundingBox    avoid_bbx = get_extents(tower_polygon(m_wipe_tower_bbx));
        // The inflated corners must stay on the bed for the router to generate a route at all:
        // clamp the box against the bed shrunk by the clearance the router adds, so a tower
        // parked near the bed edge is still routed along the clamped side instead of always
        // travelling straight across the tower.
        BoundingBox clamp_bbx = get_extents(bed);
        clamp_bbx.offset(-(scaled(wipe_tower_routing_clearance) + SCALED_EPSILON));
        avoid_bbx.min = avoid_bbx.min.cwiseMax(clamp_bbx.min);
        avoid_bbx.max = avoid_bbx.max.cwiseMin(clamp_bbx.max);
        if (avoid_bbx.min.x() >= avoid_bbx.max.x() || avoid_bbx.min.y() >= avoid_bbx.max.y())
            return {};

        Polyline    travel_polyline = generate_path_to_wipe_tower(route_start, start_wipe_pos, avoid_bbx, bed);
        std::string gcode;
        // The polyline's last point is start_wipe_pos itself — emitted by the caller.
        for (size_t i = 0; i + 1 < travel_polyline.points.size(); ++i)
            gcode += gcodegen.travel_to(travel_polyline.points[i], erMixed, "Travel to a Wipe Tower");
        return gcode;
    }

    // FanMover consumes these markers (and drops them) to avoid splitting a G1 inside custom gcode.
    // Only written when FanMover runs, the same gate as its construction in GCode::process_layers.
    static std::string wrap_custom_gcode_for_fan_mover(const FullPrintConfig &config, const std::string &gcode)
    {
        if (config.fan_speedup_time.value == 0 && config.fan_kickstart.value <= 0)
            return gcode;
        return ";_FAN_MOVER_SKIP_START\n" + gcode + ";_FAN_MOVER_SKIP_END\n";
    }

    static std::string mark_rack_filament_change(const FullPrintConfig &config, std::string gcode)
    {
        if (config.enable_pre_heating && config.handle_hotend_as_extruder)
            return ";" + GCodeProcessor::Filament_Change_GCode_Start_Tag + "\n" +
                gcode + ";" + GCodeProcessor::Filament_Change_GCode_End_Tag + "\n";
        return gcode;
    }

    std::string WipeTowerIntegration::append_tcr(GCode& gcodegen, const WipeTower::ToolChangeResult& tcr, int new_filament_id, double z) const
    {
        if (new_filament_id != -1 && new_filament_id != tcr.new_tool)
            throw Slic3r::InvalidArgument("Error: WipeTowerIntegration::append_tcr was asked to do a toolchange it didn't expect.");

        const std::optional<GCode::ToolchangePositionState> position_before_toolchange =
            gcodegen.capture_toolchange_position();

        int new_extruder_id = get_extruder_index(*m_print_config, new_filament_id);

        // Logical nozzle grouping for this print (null on paths that don't populate it).
        auto group_result = gcodegen.m_print->get_layered_nozzle_group_result();

        // nozzle_diameter has one entry per toolhead. A hotend rack changes nozzles on one toolhead, so it counts too.
        bool is_nozzle_change = !tcr.nozzle_change_result.gcode.empty() &&
                                (gcodegen.config().nozzle_diameter.size() > 1 || gcodegen.config().handle_hotend_as_extruder.value);

        std::string gcode;

        // Toolchangeresult.gcode assumes the wipe tower corner is at the origin (except for priming lines)
        // We want to rotate and shift all extrusions (gcode postprocessing) and starting and ending position
        float alpha = m_wipe_tower_rotation / 180.f * float(M_PI);

        auto transform_wt_pt = [&alpha, this](const Vec2f& pt) -> Vec2f {
            Vec2f out = Eigen::Rotation2Df(alpha) * pt;
            out += m_wipe_tower_pos + m_rib_offset;
            return out;
        };

        Vec2f start_pos = tcr.start_pos;
        Vec2f end_pos   = tcr.end_pos;
        Vec2f tool_change_start_pos = start_pos;
        if (tcr.is_tool_change)
            tool_change_start_pos = tcr.tool_change_start_pos;
        if (!tcr.priming) {
            start_pos = transform_wt_pt(start_pos);
            end_pos   = transform_wt_pt(end_pos);
            tool_change_start_pos = transform_wt_pt(tool_change_start_pos);
        }

        Vec2f wipe_tower_offset   = (tcr.priming ? Vec2f::Zero() : m_wipe_tower_pos) + m_rib_offset;
        float wipe_tower_rotation = tcr.priming ? 0.f : alpha;

        std::string tcr_rotated_gcode = post_process_wipe_tower_moves(tcr, wipe_tower_offset, wipe_tower_rotation);

        // BBS: add partplate logic
        Vec2f plate_origin_2d(m_plate_origin(0), m_plate_origin(1));

        // BBS: toolchange gcode will move to start_pos,
        // so only perform movement when printing sparse partition to support upper layer.
        // start_pos is the position in plate coordinate.
        if (!tcr.priming && tcr.is_finish_first) {
            // Move over the wipe tower.
            gcode += gcodegen.retract();
            gcodegen.m_avoid_crossing_perimeters.use_external_mp_once();
            gcode += gcodegen.travel_to(wipe_tower_point_to_object_point(gcodegen, start_pos + plate_origin_2d), erMixed,
                                        "Travel to a Wipe Tower");
            gcode += gcodegen.unretract();
        }


        double current_z = gcodegen.writer().get_position().z();
        if (z == -1.) // in case no specific z was provided, print at current_z pos
            z = current_z;
        // Orca: wipe_tower_no_sparse_layers crash guard. With sparse layers skipped the tower is
        // compacted far below the object, so descending to it is only safe once the nozzle is parked
        // over the tower - which is what the is_finish_first travel above does. Otherwise the nozzle
        // is still over the model and this descent would drive it into the print, so defer it to the
        // re-descents below, which run after the travel to the tower.
        // A layer joined to the tower layer below descends to it the same way, by less than a layer.
        const bool joined_below_layer      = m_layer_joined && !tcr.priming && (current_z - z) > EPSILON;
        const bool defer_compacted_descend = (m_sparse_layers_skipped || joined_below_layer)
            && !tcr.priming && !tcr.is_finish_first && (current_z - z) > EPSILON;
        if (!is_approx(z, current_z) && !defer_compacted_descend) {
            gcode += gcodegen.writer().retract();
            gcode += gcodegen.writer().travel_to_z(z, "Travel down to the last wipe tower layer.");
            gcode += gcodegen.writer().unretract();
        }
        // Tower compacted below the object, so any extrusion emitted without an explicit z has to be
        // pulled back down to it first.
        const bool compacted_below_object = (m_sparse_layers_skipped && z >= 0. && (tcr.print_z - z) > EPSILON) || joined_below_layer;

        // Process the end filament gcode.
        bool        add_change_filament_624 = false;
        std::string end_filament_gcode_str;
        if (gcodegen.writer().filament() != nullptr) {
            // Process the custom filament_end_gcode in case of single_extruder_multi_material.
            unsigned int        old_filament_id = gcodegen.writer().filament()->id();
            const std::string& filament_end_gcode = gcodegen.config().filament_end_gcode.get_at(old_filament_id);
            if (gcodegen.writer().filament() != nullptr && !filament_end_gcode.empty()) {
                DynamicConfig config;
                config.set_key_value("filament_extruder_id", new ConfigOptionInt((int) old_filament_id));
                config.set_key_value("current_filament_id", new ConfigOptionInt((int) old_filament_id));
                config.set_key_value("current_nozzle_id", new ConfigOptionInt(nozzle_id_for_gcode_placeholder(group_result, (int) old_filament_id, (int) gcodegen.writer().filament()->extruder_id(), m_layer_idx)));
                config.set_key_value("nozzle_diameter_at_nozzle_id", new ConfigOptionFloats(get_nozzle_diameters_by_nozzle_id(group_result.get())));
                config.set_key_value("nozzle_volume_types", new ConfigOptionStrings(get_nozzle_volume_types_by_nozzle_id(group_result.get())));
                config.set_key_value("layer_num", new ConfigOptionInt(gcodegen.m_layer_index));
                config.set_key_value("layer_z", new ConfigOptionFloat(tcr.print_z));
                config.set_key_value("max_layer_z", new ConfigOptionFloat(gcodegen.m_max_layer_z));
                if (!gcodegen.m_filament_instances_code.empty()) {
                    end_filament_gcode_str += ("M624 " + gcodegen.m_filament_instances_code + "\n");
                    gcodegen.m_filament_instances_code = "";
                    add_change_filament_624 = true;
                }
                end_filament_gcode_str += gcodegen.placeholder_parser_process("filament_end_gcode", filament_end_gcode, old_filament_id, &config);
                check_add_eol(end_filament_gcode_str);
            }
        }

        std::string toolchange_gcode_str;

        const LiftType auto_lift_type = lift_type_in_place(
            ZHopType(gcodegen.config().z_hop_types.get_at(gcodegen.get_filament_config_index((int)gcodegen.writer().filament()->id()))));

        // BBS: should be placed before toolchange parsing. A nozzle change rams and retracts on its own, so the
        // model retract stays short, unless the change only cools (idle travel) or switches the heater off: then
        // the filament stays retracted through it.
        const bool nc_cools_only = tcr.nozzle_change_result.zero_flush_idle_cooling || tcr.nozzle_change_result.heater_off_only;
        std::string toolchange_retract_str = gcodegen.retract(tcr.is_tool_change && (!is_nozzle_change || nc_cools_only), false, auto_lift_type, true);
        check_add_eol(toolchange_retract_str);

        //BBS: if needed, write the gcode_label_objects_end then priming tower, if the retract, didn't did it.
        std::string object_end_label_temp;
        gcodegen.m_writer.add_object_end_labels(object_end_label_temp);

        // Process the custom change_filament_gcode. If it is empty, provide a simple Tn command to change the filament.
        // Otherwise, leave control to the user completely.
        std::string change_filament_gcode = gcodegen.config().change_filament_gcode.value;

        bool is_used_travel_avoid_perimeter = gcodegen.m_config.prime_tower_skip_points.value;
        if (is_nozzle_change && !tcr.nozzle_change_result.is_extruder_change) is_used_travel_avoid_perimeter = false;

        // add nozzle change gcode into change filament gcode
        std::string nozzle_change_gcode_trans;
        if (is_nozzle_change) {
            // Idle travel cooling and heater-off changes run with the part fan at full speed.
            if (nc_cools_only)
                nozzle_change_gcode_trans += "M106 S255\n";
            // A heater-off change has no moves of its own.
            if (!tcr.nozzle_change_result.heater_off_only) {
            // move to start_pos before nozzle change
            // Orca: travel_to() lifts to the object layer height to clear the print. That lift is
            // needed when arriving from the model, but is a wasted full-height Z bounce when the
            // nozzle already sits on the compacted tower, so travel at the compacted z instead.
            const bool compact_intower_nc_travel = compacted_below_object
                && (tcr.print_z - gcodegen.writer().get_position().z()) > EPSILON;
            std::string start_pos_str;
            start_pos_str = gcodegen.travel_to(wipe_tower_point_to_object_point(gcodegen, transform_wt_pt(tcr.nozzle_change_result.start_pos) + plate_origin_2d), erMixed,
                "Move to nozzle change start pos", compact_intower_nc_travel ? z : DBL_MAX);
            check_add_eol(start_pos_str);
            nozzle_change_gcode_trans += start_pos_str;
            // The nozzle-change wipe below carries no explicit z, so it would extrude at the object
            // layer height and float above the compacted tower. Descend unless the travel stayed down.
            if (!compact_intower_nc_travel && compacted_below_object) {
                std::string nc_z_descend = gcodegen.writer().travel_to_z(z, "Descend to compacted wipe tower z (no sparse layers)");
                check_add_eol(nc_z_descend);
                nozzle_change_gcode_trans += nc_z_descend;
            }
            // Idle travel cooling extrudes nothing, so the filament stays retracted.
            if (!tcr.nozzle_change_result.zero_flush_idle_cooling)
                nozzle_change_gcode_trans += gcodegen.unretract();
            }
            nozzle_change_gcode_trans += transform_gcode(tcr.nozzle_change_result.gcode, tcr.nozzle_change_result.start_pos, wipe_tower_offset, wipe_tower_rotation);
            if (!tcr.nozzle_change_result.heater_off_only) {
            gcodegen.set_last_pos(wipe_tower_point_to_object_point(gcodegen, transform_wt_pt(tcr.nozzle_change_result.end_pos) + plate_origin_2d));
            gcodegen.m_wipe.reset_path();
            for (const Vec2f& wipe_pt : tcr.nozzle_change_result.wipe_path)
                gcodegen.m_wipe.path.points.emplace_back(wipe_tower_point_to_object_point(gcodegen, transform_wt_pt(wipe_pt) + plate_origin_2d));
            if (!tcr.nozzle_change_result.zero_flush_idle_cooling)
                nozzle_change_gcode_trans += gcodegen.retract(tcr.is_tool_change, false, auto_lift_type, true);
            }
            end_filament_gcode_str = nozzle_change_gcode_trans + end_filament_gcode_str;
        }

        end_filament_gcode_str = toolchange_retract_str + object_end_label_temp + end_filament_gcode_str;

        // Lift to the layer Z so the toolchange can't hit taller printed parts. Only a custom macro or
        // a switch to another physical extruder (whose firmware Tn may dock) can travel. The
        // compacted_below_object descent below brings Z back down once over the tower.
        const bool extruder_changes = gcodegen.writer().filament() != nullptr
            && gcodegen.writer().filament()->extruder_id() != unsigned(new_extruder_id);
        const bool tool_may_travel  = !change_filament_gcode.empty() || extruder_changes;
        std::string restore_layer_z_str;
        if (compacted_below_object && tool_may_travel && gcodegen.writer().get_position().z() < current_z - EPSILON) {
            restore_layer_z_str += gcodegen.writer().travel_to_z(current_z, "Restore layer Z before toolchange");
            check_add_eol(restore_layer_z_str);
        }

        std::string wipe_next_start_point_str;
        bool        need_travel_after_change_filament_gcode = false; // travel need be after the filament changed to get the correct "m_curr_extruder_id"
        if (! change_filament_gcode.empty()) {
            DynamicConfig config;
            int old_filament_id = gcodegen.writer().filament() ? (int)gcodegen.writer().filament()->id() : -1;
            int old_extruder_id = gcodegen.writer().filament() ? (int)gcodegen.writer().filament()->extruder_id() : -1;
            // Logical nozzle ids for old/new filament (null-safe -> extruder id).
            int old_nozzle_id  = nozzle_id_for_gcode_placeholder(group_result, old_filament_id, old_extruder_id, m_layer_idx);
            int next_nozzle_id = nozzle_id_for_gcode_placeholder(group_result, new_filament_id, new_extruder_id, m_layer_idx);

            config.set_key_value("previous_extruder", new ConfigOptionInt(old_filament_id));
            config.set_key_value("next_extruder", new ConfigOptionInt(new_filament_id));
            const bool is_bbl_printer = gcodegen.m_print->is_BBL_printer();
            config.set_key_value("current_hotend", new ConfigOptionInt(
                hotend_id_for_gcode_placeholder(group_result, is_bbl_printer, old_filament_id, old_extruder_id, m_layer_idx)));
            config.set_key_value("next_hotend", new ConfigOptionInt(
                hotend_id_for_gcode_placeholder(group_result, is_bbl_printer, new_filament_id, (int) gcodegen.get_extruder_id(new_filament_id), m_layer_idx)));
            config.set_key_value("current_nozzle_id", new ConfigOptionInt(old_nozzle_id));
            config.set_key_value("next_nozzle_id", new ConfigOptionInt(next_nozzle_id));
            config.set_key_value("current_filament_id", new ConfigOptionInt(old_filament_id));
            config.set_key_value("next_filament_id", new ConfigOptionInt(new_filament_id));
            // Orca: nozzle-volume variant of the old/new extruder (e.g. "Direct Drive TPU High Flow"),
            // consumed by H2D's variant-aware change_filament_gcode. Null-safe: old_extruder_id may be -1.
            {
                const auto &extruder_variants = m_print_config->printer_extruder_variant.values;
                config.set_key_value("old_extruder_variant", new ConfigOptionString(
                    (old_extruder_id >= 0 && old_extruder_id < (int) extruder_variants.size()) ? extruder_variants[old_extruder_id] : std::string()));
                config.set_key_value("new_extruder_variant", new ConfigOptionString(
                    (new_extruder_id >= 0 && new_extruder_id < (int) extruder_variants.size()) ? extruder_variants[new_extruder_id] : std::string()));
            }
            config.set_key_value("nozzle_diameter_at_nozzle_id", new ConfigOptionFloats(get_nozzle_diameters_by_nozzle_id(group_result.get())));
            config.set_key_value("nozzle_volume_types", new ConfigOptionStrings(get_nozzle_volume_types_by_nozzle_id(group_result.get())));
            config.set_key_value("layer_num", new ConfigOptionInt(gcodegen.m_layer_index));
            config.set_key_value("layer_z", new ConfigOptionFloat(tcr.print_z));
            config.set_key_value("toolchange_z", new ConfigOptionFloat(z));
            //            config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
            // BBS
            {
                GCodeWriter& gcode_writer = gcodegen.m_writer;
                FullPrintConfig& full_config = gcodegen.m_config;

                // Per-variant filament arrays can hold one column per variant a filament uses
                // under a per-layer nozzle grouping; resolve the column instead of the raw id.
                // The old filament resolves at the current layer, which is safe because the
                // per-layer maps are gap-filled carry-forward.
                size_t old_fi = (old_filament_id != -1) ? gcodegen.get_filament_config_index(old_filament_id) : 0;
                size_t new_fi = gcodegen.get_filament_config_index(new_filament_id);

                // set volumetric speed of outer wall ,ignore per obejct,just use default setting
                float outer_wall_volumetric_speed = get_outer_wall_volumetric_speed(full_config, *gcodegen.m_print, new_filament_id, (int)new_fi, gcodegen.get_extruder_id(new_filament_id));
                config.set_key_value("outer_wall_volumetric_speed", new ConfigOptionFloat(outer_wall_volumetric_speed));

                float old_retract_length = (old_filament_id != -1) ? full_config.retraction_length.get_at(old_fi) : 0;
                float new_retract_length = full_config.retraction_length.get_at(new_fi);
                float old_retract_length_toolchange = (old_filament_id != -1) ? full_config.retract_length_toolchange.get_at(old_fi) : 0;
                float new_retract_length_toolchange = full_config.retract_length_toolchange.get_at(new_fi);
                int old_filament_temp = (old_filament_id != -1) ? (gcodegen.filament_in_first_layer_phase((unsigned int) old_filament_id)? full_config.nozzle_temperature_initial_layer.get_at(old_fi) : full_config.nozzle_temperature.get_at(old_fi)) : 210;
                int new_filament_temp = gcodegen.filament_in_first_layer_phase((unsigned int) new_filament_id) ? full_config.nozzle_temperature_initial_layer.get_at(new_fi) : full_config.nozzle_temperature.get_at(new_fi);
                Vec3d nozzle_pos = gcode_writer.get_position();

                float purge_volume = tcr.purge_volume < EPSILON ? 0 : std::max(tcr.purge_volume, g_min_purge_volume);
                float filament_area = float((M_PI / 4.f) * pow(full_config.filament_diameter.get_at(new_filament_id), 2));
                float purge_length = purge_volume / filament_area;

                int old_filament_e_feedrate = (old_filament_id != -1) ? (int)(60.0 * full_config.filament_max_volumetric_speed.get_at(old_fi) / filament_area) : 200;
                old_filament_e_feedrate = old_filament_e_feedrate == 0 ? 100 : old_filament_e_feedrate;
                int new_filament_e_feedrate = (int)(60.0 * full_config.filament_max_volumetric_speed.get_at(new_fi) / filament_area);
                new_filament_e_feedrate = new_filament_e_feedrate == 0 ? 100 : new_filament_e_feedrate;
                float wipe_avoid_pos_x      = 0.f;
                {
                    //set wipe_avoid_pos_x
                    Vec2f box_min = transform_wt_pt(m_wipe_tower_bbx.min.cast<float>());
                    Vec2f box_max = transform_wt_pt(m_wipe_tower_bbx.max.cast<float>());
                    wipe_avoid_pos_x = get_wipe_avoid_pos_x(box_min, box_max, 3.f);
                }

                // Position where the nozzle waits to heat, just outside the wipe tower. Clamp X to the
                // region every extruder can reach (shared printable polygon), which equals the full
                // printable_area for all current single/dual printers, so existing output is unchanged.
                Vec2f stop_pos = tool_change_start_pos;
                {
                    BoundingBoxf bbx = m_wipe_tower_bbx;
                    bbx.translate((m_wipe_tower_pos + m_rib_offset).cast<double>());
                    stop_pos.x() += (stop_pos.x() < bbx.center().x()) ? -2.f : 2.f;
                    auto printer_bbx = unscaled(get_extents(gcodegen.m_print->get_extruder_shared_printable_polygon()));
                    if (stop_pos.x() < printer_bbx.min[0]) stop_pos.x() = float(printer_bbx.min[0]);
                    if (stop_pos.x() > printer_bbx.max[0]) stop_pos.x() = float(printer_bbx.max[0]);
                }
                config.set_key_value("wipe_tower_wait_pos_x", new ConfigOptionFloat(stop_pos.x()));
                config.set_key_value("wipe_tower_wait_pos_y", new ConfigOptionFloat(stop_pos.y()));
                config.set_key_value("wipe_tower_wait_pos_valid", new ConfigOptionBool(true));
                // Bambu Studio's names for the wait position, used by its profiles.
                config.set_key_value("wipe_tower_center_pos_x", new ConfigOptionFloat(stop_pos.x()));
                config.set_key_value("wipe_tower_center_pos_y", new ConfigOptionFloat(stop_pos.y()));
                config.set_key_value("wipe_tower_center_pos_valid", new ConfigOptionBool(true));

                config.set_key_value("max_layer_z", new ConfigOptionFloat(gcodegen.m_max_layer_z));
                config.set_key_value("relative_e_axis", new ConfigOptionBool(full_config.use_relative_e_distances));
                config.set_key_value("toolchange_count", new ConfigOptionInt((int) gcodegen.m_toolchange_count + 1));
                // BBS: fan speed is useless placeholer now, but we don't remove it to avoid
                // slicing error in old change_filament_gcode in old 3MF
                config.set_key_value("fan_speed", new ConfigOptionInt((int) 0));
                config.set_key_value("old_retract_length", new ConfigOptionFloat(old_retract_length));
                config.set_key_value("new_retract_length", new ConfigOptionFloat(new_retract_length));
                // Expose the old filament's nozzle-change retract length (filament_retract_length_nc; nil/-1 -> 0).
                config.set_key_value("filament_retract_length_nc", new ConfigOptionFloat(
                    (old_filament_id != -1) ? (float) full_config.filament_retract_length_nc.get_at(old_fi) : 0.f));
                config.set_key_value("old_retract_length_toolchange", new ConfigOptionFloat(old_retract_length_toolchange));
                config.set_key_value("new_retract_length_toolchange", new ConfigOptionFloat(new_retract_length_toolchange));
                // Current parked-retract length of the incoming filament's extruder.
                config.set_key_value("new_extruder_retracted_length",
                    new ConfigOptionFloat(gcode_writer.get_extruder_retracted_length((int) new_filament_id)));
                config.set_key_value("old_filament_temp", new ConfigOptionInt(old_filament_temp));
                int interface_temp = full_config.filament_tower_interface_print_temp.get_at(new_filament_id);
                if (interface_temp == -1)
                    interface_temp = full_config.nozzle_temperature_range_high.get_at(new_fi);
                if (full_config.enable_tower_interface_features && tcr.is_contact)
                    new_filament_temp = interface_temp;
                config.set_key_value("new_filament_temp", new ConfigOptionInt(new_filament_temp));
                if (full_config.enable_tower_interface_features && tcr.is_contact) {
                    // Rebuild in filament order: the config arrays may carry per-variant columns,
                    // while these placeholder vectors are consumed indexed by filament id.
                    size_t num_filaments = full_config.filament_type.values.size();
                    std::vector<int> temps(num_filaments);
                    std::vector<int> first_layer_temps(num_filaments);
                    for (size_t i = 0; i < num_filaments; ++i) {
                        size_t fi_i = gcodegen.get_filament_config_index((int)i);
                        temps[i]             = full_config.nozzle_temperature.get_at(fi_i);
                        first_layer_temps[i] = full_config.nozzle_temperature_initial_layer.get_at(fi_i);
                    }
                    if (new_filament_id >= 0 && new_filament_id < (int)temps.size())
                        temps[new_filament_id] = interface_temp;
                    config.set_key_value("temperature", new ConfigOptionInts(temps));
                    if (new_filament_id >= 0 && new_filament_id < (int)first_layer_temps.size())
                        first_layer_temps[new_filament_id] = interface_temp;
                    config.set_key_value("first_layer_temperature", new ConfigOptionInts(first_layer_temps));
                }
                config.set_key_value("x_after_toolchange", new ConfigOptionFloat(tool_change_start_pos(0)));
                config.set_key_value("y_after_toolchange", new ConfigOptionFloat(tool_change_start_pos(1)));
                config.set_key_value("z_after_toolchange", new ConfigOptionFloat(nozzle_pos(2)));
                config.set_key_value("first_flush_volume", new ConfigOptionFloat(purge_length / 2.f));
                config.set_key_value("second_flush_volume", new ConfigOptionFloat(purge_length / 2.f));
                config.set_key_value("old_filament_e_feedrate", new ConfigOptionInt(old_filament_e_feedrate));
                config.set_key_value("new_filament_e_feedrate", new ConfigOptionInt(new_filament_e_feedrate));
                config.set_key_value("travel_point_1_x", new ConfigOptionFloat(float(travel_point_1.x())));
                config.set_key_value("travel_point_1_y", new ConfigOptionFloat(float(travel_point_1.y())));
                config.set_key_value("travel_point_2_x", new ConfigOptionFloat(float(travel_point_2.x())));
                config.set_key_value("travel_point_2_y", new ConfigOptionFloat(float(travel_point_2.y())));
                config.set_key_value("travel_point_3_x", new ConfigOptionFloat(float(travel_point_3.x())));
                config.set_key_value("travel_point_3_y", new ConfigOptionFloat(float(travel_point_3.y())));

                {
                    size_t num_filaments = m_print_config->filament_type.values.size();
                    // Fast purge mode uses filament_flush_temp_fast; Default is inert.
                    bool   use_fast_flush = m_print_config->prime_volume_mode == PrimeVolumeMode::pvmFast;
                    std::vector<double> flush_v_speed(num_filaments);
                    std::vector<int>    flush_temps(num_filaments);
                    std::vector<double> filament_cooling_before_tower(num_filaments);
                    for (size_t idx = 0; idx < num_filaments; ++idx) {
                        size_t fi = gcodegen.get_filament_config_index(idx);
                        flush_v_speed[idx] = m_print_config->filament_flush_volumetric_speed.get_at(fi);
                        if (flush_v_speed[idx] == 0)
                            flush_v_speed[idx] = m_print_config->filament_max_volumetric_speed.get_at(fi);
                        flush_temps[idx] = use_fast_flush ? m_print_config->filament_flush_temp_fast.get_at(fi)
                                                          : m_print_config->filament_flush_temp.get_at(fi);
                        if (flush_temps[idx] == 0)
                            flush_temps[idx] = m_print_config->nozzle_temperature_range_high.get_at(fi);
                        filament_cooling_before_tower[idx] = m_print_config->filament_cooling_before_tower.get_at(fi);
                    }
                    if (tcr.is_contact || gcodegen.m_layer_index == 0)
                        std::fill(filament_cooling_before_tower.begin(), filament_cooling_before_tower.end(), 0);
                    config.set_key_value("flush_volumetric_speeds", new ConfigOptionFloats(flush_v_speed));
                    config.set_key_value("flush_temperatures", new ConfigOptionInts(flush_temps));
                    config.set_key_value("filament_cooling_before_tower", new ConfigOptionFloats(filament_cooling_before_tower));
                }
                config.set_key_value("flush_length", new ConfigOptionFloat(purge_length));
                config.set_key_value("wipe_avoid_perimeter", new ConfigOptionBool(is_used_travel_avoid_perimeter));
                config.set_key_value("wipe_avoid_pos_x", new ConfigOptionFloat(wipe_avoid_pos_x));
                config.set_key_value("is_prime_tower_interface", new ConfigOptionBool(tcr.is_contact));
                config.set_key_value("filament_tower_interface_purge_volume", new ConfigOptionFloat(full_config.filament_tower_interface_purge_volume.get_at(new_filament_id)));
                config.set_key_value("filament_tower_interface_print_temp", new ConfigOptionInt(interface_temp));

                int   flush_count = std::min(g_max_flush_count, (int) std::round(purge_volume / g_purge_volume_one_time));
                float flush_unit  = purge_length / flush_count;
                int   flush_idx   = 0;
                for (; flush_idx < flush_count; flush_idx++) {
                    char key_value[64] = {0};
                    snprintf(key_value, sizeof(key_value), "flush_length_%d", flush_idx + 1);
                    config.set_key_value(key_value, new ConfigOptionFloat(flush_unit));
                }

                for (; flush_idx < g_max_flush_count; flush_idx++) {
                    char key_value[64] = {0};
                    snprintf(key_value, sizeof(key_value), "flush_length_%d", flush_idx + 1);
                    config.set_key_value(key_value, new ConfigOptionFloat(0.f));
                }
            }
            toolchange_gcode_str = gcodegen.placeholder_parser_process("change_filament_gcode", change_filament_gcode, new_filament_id, &config);

            check_add_eol(toolchange_gcode_str);
            // Type1 wipe tower path (every BBL printer): bracket the same way set_extruder() does,
            // so FanMover doesn't split a G1 inside this custom gcode either.
            toolchange_gcode_str = wrap_custom_gcode_for_fan_mover(gcodegen.config(),
                mark_rack_filament_change(gcodegen.config(), std::move(toolchange_gcode_str)));

            //BBS
            {
                //BBS: current position and fan_speed is unclear after interting change_filament_gcode
                check_add_eol(toolchange_gcode_str);
                toolchange_gcode_str += ";_FORCE_RESUME_FAN_SPEED\n";
                gcodegen.writer().set_current_position_clear(false);
                // BBS: check whether custom gcode changes the z position. Update if changed
                double temp_z_after_tool_change;
                if (GCodeProcessor::get_last_z_from_gcode(toolchange_gcode_str, temp_z_after_tool_change)) {
                    Vec3d pos = gcodegen.writer().get_position();
                    pos(2)    = temp_z_after_tool_change;
                    gcodegen.writer().set_position(pos);
                }
            }
            need_travel_after_change_filament_gcode = true;
        }

        // The last position tracked for the head before the change G-code, in the coordinates the G-code is
        // written in. A wall the tower prints first is not tracked, so then it is where that wall started.
        // Taken while the old filament is still the active one, as its extruder offset is part of it.
        const Vec2d position_before_change_gcode = gcodegen.point_to_gcode(gcodegen.last_pos()) - plate_origin_2d.cast<double>();

        std::string toolchange_command;
        if (tcr.priming || (new_filament_id >= 0 && gcodegen.writer().need_toolchange(new_filament_id)))
            // Orca: null-safe, layer-aware nozzle lookup — group_result may be null on
            // non-multi-nozzle paths (the helper falls back to the extruder id).
            toolchange_command = gcodegen.writer().toolchange(new_filament_id,
                nozzle_id_for_gcode_placeholder(group_result, new_filament_id, new_extruder_id, m_layer_idx));
        if (!custom_gcode_changes_tool(toolchange_gcode_str, gcodegen.writer().toolchange_prefix(), new_filament_id))
            toolchange_gcode_str += toolchange_command;
        else {
            // We have informed the m_writer about the current extruder_id, we can ignore the generated G-code.
        }

        // The change G-code may move the carriage even when the incoming
        // filament uses the same physical nozzle (the common AMS case).
        // Synchronize before planning the tower-entry travel so exclusion
        // avoidance starts from the emitted position, not the stale one.
        if (position_before_toolchange)
            gcodegen.synchronize_toolchange_position(*position_before_toolchange, toolchange_gcode_str);

        // With no change G-code, the head is still over the part, or wherever the firmware's Tn left a
        // new extruder, so travel to the tower before the first wipe line. A joined layer needs the
        // travel even after the tower printed its wall first, to be over the start before it descends.
        if (!tcr.priming && !need_travel_after_change_filament_gcode &&
            (extruder_changes || (!is_nozzle_change && (!tcr.is_finish_first || joined_below_layer)))) {
            std::string start_pos_str = gcodegen.travel_to(wipe_tower_point_to_object_point(gcodegen, tool_change_start_pos + plate_origin_2d), erMixed, "Move to start pos");
            check_add_eol(start_pos_str);
            wipe_next_start_point_str = start_pos_str;
        }

        if (need_travel_after_change_filament_gcode) {
            // move to start_pos for wiping after toolchange
            if (!is_used_travel_avoid_perimeter) {
                std::string start_pos_str = gcodegen.travel_to(wipe_tower_point_to_object_point(gcodegen, tool_change_start_pos + plate_origin_2d), erMixed, "Move to start pos");
                check_add_eol(start_pos_str);
                wipe_next_start_point_str = start_pos_str;
            } else {
                // BBS:change travel_path
                // An axis the change G-code does not name in a G0 to G3 move is taken to be where it was.
                Vec3f gcode_last_pos(static_cast<float>(position_before_change_gcode.x()), static_cast<float>(position_before_change_gcode.y()), 0.f);
                GCodeProcessor::get_last_position_from_gcode(toolchange_gcode_str, gcode_last_pos);
                Vec2f       gcode_last_pos2d{gcode_last_pos[0], gcode_last_pos[1]};
                Point       gcode_last_pos2d_object = gcodegen.gcode_to_point(gcode_last_pos2d.cast<double>() + plate_origin_2d.cast<double>());
                Point       start_wipe_pos          = wipe_tower_point_to_object_point(gcodegen, tool_change_start_pos + plate_origin_2d);
                BoundingBox avoid_bbx;
                {
                    // set avoid_bbx
                    avoid_bbx            = scaled(m_wipe_tower_bbx);
                    Polygon avoid_points = avoid_bbx.polygon();
                    for (auto &p : avoid_points.points) {
                        Vec2f pp = transform_wt_pt(unscale(p).cast<float>());
                        p        = wipe_tower_point_to_object_point(gcodegen, pp + plate_origin_2d);
                    }
                    avoid_bbx = BoundingBox(avoid_points.points);
                }
                std::string travel_to_wipe_tower_gcode;
                Polyline    travel_polyline = generate_path_to_wipe_tower(gcode_last_pos2d_object, start_wipe_pos, avoid_bbx, shared_printable_area(gcodegen));

                for (size_t i = 0; i < travel_polyline.points.size(); ++i) {
                    const auto &p = travel_polyline.points[i];
                    if (i == travel_polyline.points.size() - 1) {
                        wipe_next_start_point_str = gcodegen.travel_to(p, erMixed, "Move to start pos");
                        check_add_eol(wipe_next_start_point_str);
                        break;
                    }
                    travel_to_wipe_tower_gcode += gcodegen.travel_to(p, erMixed, "Move to start pos");
                    check_add_eol(travel_to_wipe_tower_gcode);
                }
                toolchange_gcode_str += travel_to_wipe_tower_gcode;
                gcodegen.set_last_pos(start_wipe_pos);
            }
        }

        // do unretract after setting current extruder_id
        // BBS pattern: the wipe tower shifts the toolchange start position outward for the
        // tower-interface (contact) pre-extrusion and for the PETG-with-filament-switcher case;
        // the pre-extrusion material itself is laid down here as extra unretract on the approach.
        // has_filament_switcher is a develop-only key read defensively from the full config (Orca
        // does not carry it as a static PrintConfig member — same convention as
        // enable_filament_dynamic_map); no shipping profile sets it, so is_petg_pre_extrusion is
        // always false fleet-wide.
        const ConfigOptionBool* has_filament_switcher_opt = gcodegen.m_print->full_print_config().option<ConfigOptionBool>("has_filament_switcher");
        bool is_contact_pre_extrusion = tcr.is_contact && gcodegen.m_config.enable_tower_interface_features;
        bool is_petg_pre_extrusion    = !is_contact_pre_extrusion
                                        && gcodegen.config().filament_type.get_at(tcr.new_tool) == "PETG"
                                        && has_filament_switcher_opt && has_filament_switcher_opt->value;
        float extra_unretract = 0.f;
        if (is_contact_pre_extrusion)
            extra_unretract = gcodegen.m_config.filament_tower_interface_pre_extrusion_length.get_at(tcr.new_tool);
        else if (is_petg_pre_extrusion)
            extra_unretract = 2.f;
        // With the prime tower's diagonal side scrape the E deretract has to wait until after the scrape, while
        // the Z unlift still comes first, so the scrape starts at the layer Z with the filament retracted.
        std::string toolchange_unretract_str, side_scrape_unlift_str, side_scrape_deretract_str;
        if (tcr.side_scrape) {
            side_scrape_unlift_str    = gcodegen.writer().unlift();
            side_scrape_deretract_str = gcodegen.unretract(extra_unretract, /*include_unlift=*/false);
        } else {
            toolchange_unretract_str = (extra_unretract > 0.f) ? gcodegen.unretract(extra_unretract) : gcodegen.unretract();
            check_add_eol(toolchange_unretract_str);
        }

        gcodegen.placeholder_parser().set("current_extruder", new_filament_id);
        gcodegen.placeholder_parser().set("current_filament_id", new_filament_id);
        gcodegen.placeholder_parser().set("current_extruder_id", new_extruder_id);
        gcodegen.placeholder_parser().set("current_nozzle_id",
            nozzle_id_for_gcode_placeholder(group_result, new_filament_id, new_extruder_id, m_layer_idx));
        gcodegen.placeholder_parser().set("current_hotend",
            hotend_id_for_gcode_placeholder(group_result, gcodegen.m_print->is_BBL_printer(), new_filament_id, new_extruder_id, m_layer_idx));
        {
            size_t fi = gcodegen.get_filament_config_index(new_filament_id);
            gcodegen.placeholder_parser().set("retraction_distance_when_cut", gcodegen.m_config.retraction_distances_when_cut.get_at(fi));
            gcodegen.placeholder_parser().set("long_retraction_when_cut", gcodegen.m_config.long_retractions_when_cut.get_at(fi));
            gcodegen.placeholder_parser().set("retraction_distance_when_ec", gcodegen.m_config.retraction_distances_when_ec.get_at(fi));
            gcodegen.placeholder_parser().set("long_retraction_when_ec", gcodegen.m_config.long_retractions_when_ec.get_at(fi));
        }

        // Process the start filament gcode.
        std::string start_filament_gcode_str;
        const std::string &filament_start_gcode = gcodegen.config().filament_start_gcode.get_at(new_filament_id);
        if (!filament_start_gcode.empty()) {
            // Process the filament_start_gcode for the active filament only.
            DynamicConfig config;
            config.set_key_value("filament_extruder_id", new ConfigOptionInt(new_filament_id));
            config.set_key_value("current_filament_id", new ConfigOptionInt(new_filament_id));
            config.set_key_value("current_nozzle_id", new ConfigOptionInt(nozzle_id_for_gcode_placeholder(group_result, new_filament_id, new_extruder_id, m_layer_idx)));
            config.set_key_value("nozzle_diameter_at_nozzle_id", new ConfigOptionFloats(get_nozzle_diameters_by_nozzle_id(group_result.get())));
            config.set_key_value("nozzle_volume_types", new ConfigOptionStrings(get_nozzle_volume_types_by_nozzle_id(group_result.get())));
            config.set_key_value("layer_num", new ConfigOptionInt(gcodegen.m_layer_index));
            config.set_key_value("layer_z", new ConfigOptionFloat(tcr.print_z));
            config.set_key_value("max_layer_z", new ConfigOptionFloat(gcodegen.m_max_layer_z));
            start_filament_gcode_str = gcodegen.placeholder_parser_process("filament_start_gcode", filament_start_gcode, new_filament_id, &config);
            if (add_change_filament_624) {
                start_filament_gcode_str += "M625\n";
                add_change_filament_624 = false;
            }
            check_add_eol(start_filament_gcode_str);
        }

        // With the side scrape, filament_start only carries the Z unlift; the E deretract comes through the
        // [wipe_tower_deretract_gcode] placeholder after the scrape.
        start_filament_gcode_str = start_filament_gcode_str + wipe_next_start_point_str +
                                   (tcr.side_scrape ? side_scrape_unlift_str : toolchange_unretract_str);

        // Orca: the custom change_filament_gcode lifts to the object layer height and the unretract
        // de-hops back to it, so every tower extrusion emitted after it (purge moves, and the wall
        // when it prints after the toolchange) would float above the compacted tower. Descend first.
        if (compacted_below_object) {
            std::string z_descend = gcodegen.writer().travel_to_z(z, "Descend to compacted wipe tower z (no sparse layers)");
            check_add_eol(z_descend);
            start_filament_gcode_str += z_descend;
        }

        // Insert the end filament, toolchange, and start filament gcode into the generated gcode.
        DynamicConfig config;
        config.set_key_value("filament_end_gcode", new ConfigOptionString(end_filament_gcode_str));
        config.set_key_value("restore_layer_z_before_toolchange", new ConfigOptionString(restore_layer_z_str));
        config.set_key_value("change_filament_gcode", new ConfigOptionString(toolchange_gcode_str));
        config.set_key_value("filament_start_gcode", new ConfigOptionString(start_filament_gcode_str));
        config.set_key_value("wipe_tower_deretract_gcode", new ConfigOptionString(tcr.side_scrape ? side_scrape_deretract_str : std::string()));
        // The two side scrape Z placeholders. The tower computed the scrape against the Z it planned this layer
        // at, which wipe_tower_no_sparse_layers replaces by a compacted, lower Z.
        double scrape_z_top = tcr.print_z;
        double scrape_z_low = tcr.side_scrape_z_low;
        if (tcr.side_scrape) {
            if (m_sparse_layers_skipped && m_layer_idx >= 0 && size_t(m_layer_idx) < m_compacted_tower_z.size()) {
                // Compacted tower: descend the requested depth below the printed tower top, but stay above the
                // brim chamfer flare at the tower base.
                scrape_z_top = m_compacted_tower_z[m_layer_idx];
                scrape_z_low = std::max(scrape_z_top - double(tcr.side_scrape_depth),
                                        compacted_tower_base_z() + double(tcr.side_scrape_min_height_above_base));
            }
            scrape_z_low = std::min(scrape_z_low, scrape_z_top);
        }
        config.set_key_value("wipe_tower_scrape_z_top", new ConfigOptionString(float_to_string_decimal_point(scrape_z_top, 3)));
        config.set_key_value("wipe_tower_scrape_z_low", new ConfigOptionString(float_to_string_decimal_point(scrape_z_low, 3)));
        std::string tcr_gcode, tcr_escaped_gcode = gcodegen.placeholder_parser_process("tcr_rotated_gcode", tcr_rotated_gcode, new_filament_id, &config);
        unescape_string_cstyle(tcr_escaped_gcode, tcr_gcode);
        gcode += tcr_gcode;
        // Count the toolchange only when the emitted block really changed the tool —
        // tower visits without a filament change must not advance the ordinal.
        if (custom_gcode_changes_tool(tcr_gcode, gcodegen.writer().toolchange_prefix(), new_filament_id))
            gcodegen.m_toolchange_count++;
        if (new_filament_id >= 0)
            gcodegen.record_rack_nozzle_filament(new_filament_id);
        check_add_eol(toolchange_gcode_str);

        // SoftFever: set new PA for new filament
        gcode += gcodegen.set_filament_pressure_advance(new_filament_id);

        // A phony move to the end position at the wipe tower.
        gcodegen.writer().travel_to_xy((end_pos + plate_origin_2d).cast<double>());
        gcodegen.set_last_pos(wipe_tower_point_to_object_point(gcodegen, end_pos + plate_origin_2d));
        if (!is_approx(z, current_z)) {
            gcode += gcodegen.writer().retract();
            gcode += gcodegen.writer().travel_to_z(current_z, "Travel back up to the topmost object layer.");
            gcode += gcodegen.writer().unretract();
        }

        else {
            // Prepare a future wipe.
            gcodegen.m_wipe.reset_path();
            for (const Vec2f &wipe_pt : tcr.wipe_path)
                gcodegen.m_wipe.path.points.emplace_back(wipe_tower_point_to_object_point(gcodegen, transform_wt_pt(wipe_pt) + plate_origin_2d));
            gcode += gcodegen.retract(false, false, auto_lift_type, true);
        }

        // Let the planner know we are traveling between objects.
        gcodegen.m_avoid_crossing_perimeters.use_external_mp_once();
        if (position_before_toolchange)
            gcodegen.synchronize_toolchange_position(*position_before_toolchange, gcode);
        return gcode;
    }

    double WipeTowerIntegration::compacted_tower_base_z() const
    {
        // compute_compacted_wipe_tower_z() holds the tower's base z (z_offset) until the first layer that really
        // prints a tower, so the first larger entry is that layer's print z.
        for (float z : m_compacted_tower_z)
            if (z > m_compacted_tower_base_z + float(EPSILON))
                return z;
        return m_compacted_tower_base_z;
    }

    std::string WipeTowerIntegration::append_tcr2(GCode                             &gcodegen,
                                                  const WipeTower::ToolChangeResult &tcr,
                                                  int                                new_extruder_id,
                                                  double                             z,
                                                  std::optional<double>              object_z) const
    {
        if (new_extruder_id != -1 && new_extruder_id != tcr.new_tool)
            throw Slic3r::InvalidArgument("Error: WipeTowerIntegration::append_tcr was asked to do a toolchange it didn't expect.");

        if (!tcr.segments.empty()) {
            std::string gcode;
            const double current_z = gcodegen.writer().get_position().z() - gcodegen.writer().get_zhop();
            // The outgoing ram and incoming purge are one visit. Stay above the
            // stepped tower between segments and leave the next extrusion to
            // choose its destination instead of returning to the old tool's endpoint.
            for (const auto &segment : tcr.segments)
                gcode += append_tcr2(gcodegen, segment, segment.new_tool,
                    segment.print_z + m_print_config->z_offset.value, current_z);
            gcodegen.m_avoid_crossing_perimeters.use_external_mp_once();
            gcodegen.writer().set_lifted_z(current_z);
            return gcode;
        }

        const std::optional<GCode::ToolchangePositionState> position_before_toolchange =
            gcodegen.capture_toolchange_position();

        std::string gcode;

        // Toolchangeresult.gcode assumes the wipe tower corner is at the origin (except for priming lines)
        // We want to rotate and shift all extrusions (gcode postprocessing) and starting and ending position
        float alpha = m_wipe_tower_rotation / 180.f * float(M_PI);

        // Priming lines are absolute bed moves; everything else is tower-local
        // (transform_wt2_pt).
        Vec2f start_pos = tcr.start_pos;
        Vec2f end_pos   = tcr.end_pos;
        if (!tcr.priming) {
            start_pos = transform_wt2_pt(start_pos + tcr.column_offset);
            end_pos   = transform_wt2_pt(end_pos + tcr.column_offset);
        }

        Vec2f wipe_tower_offset   = tcr.priming ? Vec2f::Zero() : Vec2f(m_wipe_tower_pos + Eigen::Rotation2Df(alpha) * (m_rib_offset + tcr.column_offset));
        float wipe_tower_rotation = tcr.priming ? 0.f : alpha;
        Vec2f plate_origin_2d(m_plate_origin(0), m_plate_origin(1));


        std::string tcr_rotated_gcode = post_process_wipe_tower_moves(tcr, wipe_tower_offset, wipe_tower_rotation);

        // A preceding tower visit may still be lifted above a taller region.
        // Independent segments establish their clearance before any descent.
        if (!tcr.independent_column)
            gcode += gcodegen.writer().unlift();

        double current_z = object_z.value_or(gcodegen.writer().get_position().z() - gcodegen.writer().get_zhop());


        if (z == -1.) // in case no specific z was provided, print at current_z pos
            z = current_z;

        double column_clearance_z = current_z;
        if (tcr.independent_column) {
            m_highest_tool_column_z = std::max(m_highest_tool_column_z, z);
            column_clearance_z = std::max(current_z, m_highest_tool_column_z) + 0.2;
            gcode += gcodegen.retract();
            gcode += gcodegen.writer().travel_to_z(column_clearance_z, "Clear stepped tower surface", true);
        }

        const bool needs_toolchange = gcodegen.writer().need_toolchange(new_extruder_id);
        const bool will_go_down     = tcr.independent_column || !is_approx(z, current_z);
        const bool is_ramming       = (gcodegen.config().single_extruder_multi_material) ||
                                (!gcodegen.config().single_extruder_multi_material &&
                                 gcodegen.config().filament_multitool_ramming.get_at(gcodegen.get_filament_config_index(tcr.initial_tool)));
        // Stay retracted for a tool change whose outgoing tool extrudes nothing on the tower before the change retracts it again.
        const bool unretract_on_arrival = tcr.unretract_on_arrival || tcr.priming || new_extruder_id < 0 || !needs_toolchange;
        // Orca: user-facing override (Printer Settings > Wipe tower > "Tool change on wipe tower").
        // Forces the toolhead to travel over the wipe tower before issuing Tx even on multi-toolhead
        // printers without ramming, where Orca would otherwise emit Tx in place (potentially over the part).
        const bool tool_change_on_wipe_tower = gcodegen.config().tool_change_on_wipe_tower.value;
        const bool should_travel_to_tower = !tcr.priming && (tcr.force_travel || tcr.independent_column // wipe tower says so
                                                             || !needs_toolchange // this is just finishing the tower with no toolchange
                                                             || will_go_down // Make sure to move to prime tower before moving down
                                                             || is_ramming
                                                             || tool_change_on_wipe_tower);

        const Point start_wipe_pos     = wipe_tower_point_to_object_point(gcodegen, start_pos + plate_origin_2d);
        const bool travel_to_tower_now = should_travel_to_tower || gcodegen.m_need_change_layer_lift_z;
        if (travel_to_tower_now) {
            // FIXME: It would be better if the wipe tower set the force_travel flag for all toolchanges,
            // then we could simplify the condition and make it more readable.

            // Orca: pass the configured lift type, as append_tcr does above. lazy_lift() keeps
            // the first type it is given, so the NormalLift default would pin this hop to a
            // standing move. Slope and spiral both need a known head position.
            LiftType lift_type = LiftType::NormalLift;
            if (gcodegen.writer().filament() != nullptr && gcodegen.writer().is_current_position_clear()) {
                ZHopType z_hop_type = ZHopType(gcodegen.config().z_hop_types.get_at(
                    gcodegen.get_filament_config_index((int) gcodegen.writer().filament()->id())));
                if (z_hop_type == ZHopType::zhtAuto)
                    z_hop_type = ZHopType::zhtSpiral;
                lift_type = gcodegen.to_lift_type(z_hop_type);
            }
            gcode += gcodegen.retract(false, false, lift_type);
            gcodegen.m_avoid_crossing_perimeters.use_external_mp_once();
            if (!tcr.priming && gcodegen.last_pos_defined())
                gcode += travel_to_tower_gap(gcodegen, gcodegen.last_pos(), start_wipe_pos);
            gcode += gcodegen.travel_to(start_wipe_pos, erMixed, "Travel to a Wipe Tower");
            gcode += unretract_on_arrival ? gcodegen.unretract() : gcodegen.writer().unlift();
        } else {
            // When this is multiextruder printer without any ramming, we can just change
            // the tool without travelling to the tower. The tower entry travel then lives
            // inside the tcr gcode; with skip points on it is rerouted below, once the
            // toolchange gcode (and the head position it ends at) is known.
        }

        if (will_go_down) {
            gcode += gcodegen.writer().retract();
            gcode += gcodegen.writer().travel_to_z(z, "Travel down to the last wipe tower layer.");
            if (unretract_on_arrival)
                gcode += gcodegen.writer().unretract();
        }

        // Orca: retract and lift for the tower's travel between its tool change and the layer finish like for
        // any travel, with the filament that crosses and at the tower Z, but without a wipe: the wipe path is on
        // the object. A change without ramming that follows retracts that filament further, so it stays retracted.
        std::string crossing_retraction;
        std::string crossing_deretraction;
        const auto retract_for_crossing = [&gcodegen, &crossing_retraction, &crossing_deretraction](bool deretract) {
            gcodegen.m_wipe.reset_path();
            crossing_retraction   = gcodegen.retract(false, false, LiftType::NormalLift, true);
            crossing_deretraction = deretract ? gcodegen.unretract() : gcodegen.writer().unlift();
        };
        if (tcr.crossing_needs_retraction && tcr.is_finish_first)
            retract_for_crossing(is_ramming || !needs_toolchange);

        std::string toolchange_gcode_str;
        std::string deretraction_str;
        std::string restore_layer_z_str;
        int toolchange_temp_override = -1;
        int interface_temp = -1;
        if (tcr.priming || (new_extruder_id >= 0 && needs_toolchange)) {
            if (is_ramming)
                gcodegen.m_wipe.reset_path();                                           // We don't want wiping on the ramming lines.
            if (gcodegen.config().enable_tower_interface_features && tcr.is_contact) {
                interface_temp = gcodegen.config().filament_tower_interface_print_temp.get_at(new_extruder_id);
                if (interface_temp == -1)
                    interface_temp = gcodegen.config().nozzle_temperature_range_high.get_at(gcodegen.get_filament_config_index(new_extruder_id));
                toolchange_temp_override = interface_temp;
            }
            // Lift to the layer Z so the toolchange can't hit taller printed parts. Only a custom macro
            // or a switch to another physical extruder (whose firmware Tn may dock) can travel.
            const bool tool_may_travel = !gcodegen.config().change_filament_gcode.value.empty()
                || (gcodegen.writer().filament() != nullptr
                    && gcodegen.writer().filament()->extruder_id() != get_extruder_index(*m_print_config, new_extruder_id));
            if (will_go_down && tool_may_travel && gcodegen.config().enable_prime_tower) {
                restore_layer_z_str += gcodegen.writer().travel_to_z(column_clearance_z, "Restore layer Z before toolchange");
                check_add_eol(restore_layer_z_str);
            }
            toolchange_gcode_str = gcodegen.set_extruder(new_extruder_id, tcr.print_z, false, toolchange_temp_override,
                                                         WipeTower2::wait_for_temp_enabled(gcodegen.m_config)); // TODO: toolchange_z vs print_z
            if (!travel_to_tower_now && !tcr.priming && WipeTower2::use_gap_wall(gcodegen.m_config)) {
                // The tool changed in place (multi-tool printer without ramming), so the
                // tower entry is the tcr's own positioning move — a straight line across
                // the printed wall. Route it around the tower and in through the wall
                // opening instead, riding at the end of the change_filament_gcode
                // substitution so the generator's positioning move degrades to a
                // zero-length one (append_tcr parity: travel after the filament change,
                // retracted, with the new filament).
                Vec3f last_gcode_pos = gcodegen.writer().get_position().cast<float>();
                Point route_start;
                bool  have_start = false;
                if (GCodeProcessor::get_last_position_from_gcode(toolchange_gcode_str, last_gcode_pos)) {
                    // A custom change_filament_gcode may have moved the head (tool docks
                    // etc.); recover the real position from the emitted gcode.
                    route_start = gcodegen.gcode_to_point(Vec2d(last_gcode_pos.x(), last_gcode_pos.y()) + plate_origin_2d.cast<double>());
                    have_start  = true;
                } else if (gcodegen.last_pos_defined()) {
                    route_start = gcodegen.last_pos();
                    have_start  = true;
                }
                if (have_start) {
                    gcodegen.set_last_pos(route_start);
                    gcodegen.m_avoid_crossing_perimeters.use_external_mp_once();
                    std::string travel = travel_to_tower_gap(gcodegen, route_start, start_wipe_pos);
                    travel += gcodegen.travel_to(start_wipe_pos, erMixed, "Travel to a Wipe Tower");
                    check_add_eol(travel);
                    toolchange_gcode_str += travel;
                    gcodegen.set_last_pos(start_wipe_pos);
                }
            }
            if (gcodegen.config().enable_prime_tower) {
                deretraction_str += gcodegen.writer().travel_to_z(z, "Force restore layer Z", true);
                Vec3d position{gcodegen.writer().get_position()};
                position.z() = z;
                gcodegen.writer().set_position(position);
                deretraction_str += gcodegen.unretract();
            }
        }
        if (tcr.crossing_needs_retraction && !tcr.is_finish_first)
            retract_for_crossing(true);

        if (toolchange_temp_override > 0) {
            // new_extruder_id is the incoming filament id; resolve its per-variant config column.
            size_t new_fi = gcodegen.get_filament_config_index(new_extruder_id);
            int base_temp = gcodegen.filament_in_first_layer_phase((unsigned int) new_extruder_id) ? gcodegen.config().nozzle_temperature_initial_layer.get_at(new_fi)
                                                      : gcodegen.config().nozzle_temperature.get_at(new_fi);
            if (std::abs(tcr.print_z) < EPSILON)
                base_temp = gcodegen.config().nozzle_temperature_initial_layer.get_at(new_fi);
            // This pass strips the M109 that OozePrevention::post_toolchange just emitted into
            // toolchange_gcode_str, so it must look for the tool index that emission actually
            // wrote -- physical, translated by GCodeWriter::set_temperature -- not the logical
            // id the temperature lookups above use. Matching on the logical id would leave the
            // blocking M109 in place and silently defeat the tower interface temperature.
            // The sibling scan below also uses physical heater ids for WipeTower2 output.
            const int heater_id = imex_physical_heater_for(
                gcodegen.config().is_imex.value, gcodegen.config().physical_extruder_map, new_extruder_id);
            const std::string t_token = " T" + std::to_string(heater_id);
            std::string out;
            out.reserve(toolchange_gcode_str.size());
            size_t pos = 0;
            while (pos < toolchange_gcode_str.size()) {
                size_t line_end = toolchange_gcode_str.find('\n', pos);
                if (line_end == std::string::npos)
                    line_end = toolchange_gcode_str.size();
                std::string line = toolchange_gcode_str.substr(pos, line_end - pos);
                std::string trimmed = line;
                trimmed.erase(0, trimmed.find_first_not_of(" \t"));
                bool skip_line = false;
                if (boost::starts_with(trimmed, "M109")) {
                    bool matches_extruder = trimmed.find(t_token) != std::string::npos;
                    if (!matches_extruder) {
                        size_t t_pos = trimmed.find('T');
                        if (t_pos != std::string::npos) {
                            size_t t_end = trimmed.find_first_not_of("0123456789", t_pos + 1);
                            const std::string t_val = trimmed.substr(t_pos + 1, t_end == std::string::npos ? std::string::npos : t_end - (t_pos + 1));
                            if (!t_val.empty()) {
                                try {
                                    matches_extruder = std::stoi(t_val) == heater_id;
                                } catch (...) {
                                    matches_extruder = false;
                                }
                            }
                        }
                    }
                    if (matches_extruder) {
                        size_t s_pos = trimmed.find('S');
                        if (s_pos != std::string::npos) {
                            size_t s_end = trimmed.find_first_not_of("0123456789", s_pos + 1);
                            const std::string s_val = trimmed.substr(s_pos + 1, s_end == std::string::npos ? std::string::npos : s_end - (s_pos + 1));
                            if (!s_val.empty()) {
                                try {
                                    skip_line = std::stoi(s_val) == base_temp;
                                } catch (...) {
                                    skip_line = false;
                                }
                            }
                        }
                    }
                }
                if (!skip_line) {
                    out.append(line);
                    if (line_end < toolchange_gcode_str.size())
                        out.push_back('\n');
                }
                pos = line_end + 1;
            }
            toolchange_gcode_str.swap(out);
        }

        // On a stepped tower the toolchange template may only select the incoming tool.
        // Keep the tower's own interface wait unless the template already waited for that heater.
        bool strip_interface_wait = !tcr.independent_column;
        if (tcr.independent_column && interface_temp > 0 && !WipeTower2::wait_for_temp_enabled(gcodegen.m_config)) {
            const int heater = imex_physical_heater_for(
                gcodegen.config().is_imex.value, gcodegen.config().physical_extruder_map, new_extruder_id);
            GCodeReader reader;
            reader.parse_buffer(toolchange_gcode_str, [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
                float target, tool;
                if (line.cmd_is("M109") && (line.has_value('S', target) || line.has_value('R', target)) &&
                    target == interface_temp && (!line.has_value('T', tool) || tool == heater))
                    strip_interface_wait = true;
            });
        }
        if (toolchange_temp_override > 0 && interface_temp > 0 && strip_interface_wait) {
            const int heater_id = imex_physical_heater_for(
                gcodegen.config().is_imex.value, gcodegen.config().physical_extruder_map, new_extruder_id);
            const std::string t_token = " T" + std::to_string(heater_id);
            std::string out;
            out.reserve(tcr_rotated_gcode.size());
            size_t pos = 0;
            while (pos < tcr_rotated_gcode.size()) {
                size_t line_end = tcr_rotated_gcode.find('\n', pos);
                if (line_end == std::string::npos)
                    line_end = tcr_rotated_gcode.size();
                std::string line = tcr_rotated_gcode.substr(pos, line_end - pos);
                std::string trimmed = line;
                trimmed.erase(0, trimmed.find_first_not_of(" \t"));
                bool skip_line = false;
                if (boost::starts_with(trimmed, "M109") && trimmed.find(WipeTower2::wait_for_temp_tag()) == std::string::npos) {
                    bool matches_extruder = true;
                    if (trimmed.find('T') != std::string::npos)
                        matches_extruder = trimmed.find(t_token) != std::string::npos;
                    if (matches_extruder) {
                        size_t s_pos = trimmed.find('S');
                        if (s_pos != std::string::npos) {
                            size_t s_end = trimmed.find_first_not_of("0123456789", s_pos + 1);
                            const std::string s_val = trimmed.substr(s_pos + 1, s_end == std::string::npos ? std::string::npos : s_end - (s_pos + 1));
                            if (!s_val.empty()) {
                                try {
                                    skip_line = std::stoi(s_val) == interface_temp;
                                } catch (...) {
                                    skip_line = false;
                                }
                            }
                        }
                    }
                }
                if (skip_line) {
                    // Also drop the planner sync WipeTower2 put right before the stripped M109.
                    const std::string sync = flush_planner_queue_command(gcodegen.config().gcode_flavor.value);
                    if (boost::ends_with(out, sync))
                        out.resize(out.size() - sync.size());
                } else {
                    out.append(line);
                    if (line_end < tcr_rotated_gcode.size())
                        out.push_back('\n');
                }
                pos = line_end + 1;
            }
            tcr_rotated_gcode.swap(out);
        }

        // Insert the toolchange and deretraction gcode into the generated gcode.

        DynamicConfig config;
        config.set_key_value("change_filament_gcode", new ConfigOptionString(toolchange_gcode_str));
        config.set_key_value("deretraction_from_wipe_tower_generator", new ConfigOptionString(deretraction_str));
        config.set_key_value("restore_layer_z_before_toolchange", new ConfigOptionString(restore_layer_z_str));
        config.set_key_value("wipe_tower_crossing_retraction", new ConfigOptionString(crossing_retraction));
        config.set_key_value("wipe_tower_crossing_deretraction", new ConfigOptionString(crossing_deretraction));
        config.set_key_value("layer_num", new ConfigOptionInt(gcodegen.m_layer_index));
        config.set_key_value("layer_z", new ConfigOptionFloat(tcr.print_z));
        config.set_key_value("toolchange_z", new ConfigOptionFloat(z));

        std::string tcr_gcode,
            tcr_escaped_gcode = gcodegen.placeholder_parser_process("tcr_rotated_gcode", tcr_rotated_gcode, new_extruder_id, &config);
        unescape_string_cstyle(tcr_escaped_gcode, tcr_gcode);
        gcode += tcr_gcode;
        check_add_eol(toolchange_gcode_str);

        // SoftFever: set new PA for new filament
        if (new_extruder_id != -1)
            gcode += gcodegen.set_filament_pressure_advance(new_extruder_id);

        // A phony move to the end position at the wipe tower.
        gcodegen.writer().travel_to_xy((end_pos + plate_origin_2d).cast<double>());
        gcodegen.set_last_pos(wipe_tower_point_to_object_point(gcodegen, end_pos + plate_origin_2d));
        if (tcr.independent_column) {
            gcodegen.m_wipe.reset_path();
            gcode += gcodegen.retract();
            gcode += gcodegen.writer().travel_to_z(column_clearance_z, "Clear stepped tower surface");
            // Keep the outgoing rammed tool retracted. The next column or model
            // extrusion restores pressure at its destination, not over the part.
        } else if (!is_approx(z, current_z)) {
            gcode += gcodegen.writer().retract();
            gcode += gcodegen.writer().travel_to_z(current_z, "Travel back up to the topmost object layer.");
            gcode += gcodegen.writer().unretract();
        }

        else {
            // Prepare a future wipe.
            gcodegen.m_wipe.reset_path();
            for (const Vec2f& wipe_pt : tcr.wipe_path)
                gcodegen.m_wipe.path.points.emplace_back(wipe_tower_point_to_object_point(gcodegen, transform_wt2_pt(wipe_pt + tcr.column_offset) + plate_origin_2d));
        }

        // Let the planner know we are traveling between objects.
        gcodegen.m_avoid_crossing_perimeters.use_external_mp_once();
        if (position_before_toolchange)
            gcodegen.synchronize_toolchange_position(*position_before_toolchange, gcode);
        return gcode;
    }

    // This function postprocesses gcode_original, rotates and moves all G1 extrusions and returns resulting gcode
    // Starting position has to be supplied explicitely (otherwise it would fail in case first G1 command only contained one coordinate)
    std::string WipeTowerIntegration::post_process_wipe_tower_moves(const WipeTower::ToolChangeResult& tcr, const Vec2f& translation, float angle) const
    {
        Vec2f extruder_offset;
        if (m_single_extruder_multi_material)
            extruder_offset = m_extruder_offsets[0].cast<float>();
        else
            extruder_offset = m_extruder_offsets[tcr.initial_tool].cast<float>();

        std::istringstream gcode_str(tcr.gcode);
        std::string gcode_out;
        std::string line;
        Vec2f pos = tcr.start_pos;
        auto  trans_pos = [wt_rot = Eigen::Rotation2Df(angle), &translation](const Vec2f& p) -> Vec2f { return wt_rot * p + translation; };
        Vec2f transformed_pos = trans_pos(pos);
        Vec2f old_pos(-1000.1f, -1000.1f);

        while (gcode_str) {
            std::getline(gcode_str, line);  // we read the gcode line by line

            // All G1 commands should be translated and rotated. X and Y coords are
            // only pushed to the output when they differ from last time.
            // WT generator can override this by appending the never_skip_tag
            if (line.find("G1 ") == 0 || line.find("G2 ") == 0 || line.find("G3 ") == 0) {
                std::string cur_gcode_start = line.find("G1 ") == 0 ? "G1 " : (line.find("G2 ") == 0 ? "G2 " : "G3 ");
                bool        never_skip      = false;
                auto        it              = line.find(WipeTower::never_skip_tag());
                if (it != std::string::npos) {
                    // remove the tag and remember we saw it
                    never_skip = true;
                    line.erase(it, it + WipeTower::never_skip_tag().size());
                }
                std::ostringstream line_out;
                std::istringstream line_str(line);
                line_str >> std::noskipws; // don't skip whitespace
                char ch = 0;
                while (line_str >> ch) {
                    if (ch == 'X' || ch == 'Y')
                        line_str >> (ch == 'X' ? pos.x() : pos.y());
                    else
                        line_out << ch;
                }
                // Strip original wipe tower X/Y even if position unchanged (fixes out of bed moves).
                line = line_out.str();

                transformed_pos = trans_pos(pos);

                if (transformed_pos != old_pos || never_skip) {
                    std::ostringstream oss;
                    oss << std::fixed << std::setprecision(3) << cur_gcode_start;
                    if (transformed_pos.x() != old_pos.x() || never_skip)
                        oss << " X" << transformed_pos.x() - extruder_offset.x();
                    if (transformed_pos.y() != old_pos.y() || never_skip)
                        oss << " Y" << transformed_pos.y() - extruder_offset.y();
                    oss << " ";
                    line.replace(line.find(cur_gcode_start), 3, oss.str());
                    old_pos = transformed_pos;
                }
            }

            gcode_out += line + "\n";

            // If this was a toolchange command, we should change current extruder offset
            if (line == "[change_filament_gcode]") {
                // BBS
                if (!m_single_extruder_multi_material) {
                    extruder_offset = m_extruder_offsets[tcr.new_tool].cast<float>();

                    // If the extruder offset changed, add an extra move so everything is continuous
                    if (extruder_offset != m_extruder_offsets[tcr.initial_tool].cast<float>()) {
                        std::ostringstream oss;
                        oss << std::fixed << std::setprecision(3)
                            << "G1 X" << transformed_pos.x() - extruder_offset.x()
                            << " Y" << transformed_pos.y() - extruder_offset.y()
                            << "\n";
                        gcode_out += oss.str();
                    }
                }
                old_pos = Vec2f{-1000.1f, -1000.1f};
                pos     = tcr.tool_change_start_pos;
                transformed_pos = trans_pos(pos);
            }
        }
        return gcode_out;
    }



    std::string WipeTowerIntegration::prime(GCode &gcodegen)
    {
        std::string gcode;
        for (const WipeTower::ToolChangeResult &tcr : m_priming) {
            if (!tcr.extrusions.empty())
                gcode += append_tcr2(gcodegen, tcr, tcr.new_tool);
        }
        return gcode;
    }

    std::string WipeTowerIntegration::tool_change(GCode &gcodegen, int extruder_id, bool finish_layer)
    {
        std::string gcode;

        assert(m_layer_idx >= 0);
        if (m_layer_idx >= (int) m_tool_changes.size())
            return gcode;
        // The multi-diameter tower folds layers into the slab of a layer above. Such a layer carries no result.
        if (this->layer_without_tower())
            return gcode;
        if (gcodegen.wipe_tower_type() == WipeTowerType::Type2) {
            if (gcodegen.writer().need_toolchange(extruder_id) || finish_layer) {
                if (m_layer_idx < (int) m_tool_changes.size()) {
                    if (!(size_t(m_tool_change_idx) < m_tool_changes[m_layer_idx].size()))
                        throw Slic3r::RuntimeError(_(L("Wipe tower generation failed, possibly due to empty first layer.")));

                    // Calculate where the wipe tower layer will be printed. -1 means that print z will not change,
                    // resulting in a wipe tower with sparse layers.
                    double wipe_tower_z  = -1;
                    // Folded into a later, thicker layer that prints at its own z: nothing to emit.
                    bool   ignore_sparse = wipe_tower_layer_is_combined_away(m_tool_changes[m_layer_idx]);
                    if (m_sparse_layers_skipped) {
                        wipe_tower_z  = m_last_wipe_tower_print_z;
                        ignore_sparse = wipe_tower_layer_is_sparse(m_tool_changes[m_layer_idx]) && m_layer_idx != 0;
                        if (m_tool_change_idx == 0 && !ignore_sparse)
                        wipe_tower_z = m_last_wipe_tower_print_z + m_tool_changes[m_layer_idx].front().layer_height;
                    } else if (m_layer_joined)
                        wipe_tower_z = joined_tower_z();

                    if (!ignore_sparse) {
                        gcode += append_tcr2(gcodegen, m_tool_changes[m_layer_idx][m_tool_change_idx++], extruder_id, wipe_tower_z);
                        m_last_wipe_tower_print_z = wipe_tower_z;
                    }
                }
            }
        } else {
            // A layer the tower dropped (see is_empty_wipe_tower_gcode()) has nothing to emit.
            if (m_tool_changes[m_layer_idx].empty())
                return gcode;
            // Calculate where the wipe tower layer will be printed. -1 means that print z will not change,
            // resulting in a wipe tower with sparse layers.
            double wipe_tower_z  = -1;
            // Folded into a later, thicker layer that prints at its own z: nothing to emit.
            bool   ignore_sparse = wipe_tower_layer_is_combined_away(m_tool_changes[m_layer_idx]);
            if (m_sparse_layers_skipped) {
                ignore_sparse = wipe_tower_layer_is_sparse(m_tool_changes[m_layer_idx]);
                wipe_tower_z  = m_compacted_tower_z[m_layer_idx];
            } else if (m_layer_joined)
                wipe_tower_z = joined_tower_z();

            if ((m_enable_timelapse_print || m_enable_wrapping_detection) && m_is_first_print) {
                gcode += append_tcr(gcodegen, m_tool_changes[m_layer_idx][0], m_tool_changes[m_layer_idx][0].new_tool, wipe_tower_z);
                m_tool_change_idx++;
                m_is_first_print = false;
            }

            if (gcodegen.writer().need_toolchange(extruder_id) || finish_layer) {
                if (!(size_t(m_tool_change_idx) < m_tool_changes[m_layer_idx].size()))
                    throw Slic3r::RuntimeError(_(L("Wipe tower generation failed, possibly due to empty first layer.")));

                if (!ignore_sparse)
                    gcode += append_tcr(gcodegen, m_tool_changes[m_layer_idx][m_tool_change_idx++], extruder_id, wipe_tower_z);
            }
        }

        return gcode;
    }

    bool WipeTowerIntegration::is_empty_wipe_tower_gcode(GCode &gcodegen, int extruder_id, bool finish_layer)
    {
        assert(m_layer_idx >= 0);
        if (m_layer_idx >= (int) m_tool_changes.size())
            return true;
        // Mixed nozzle sizes: the tower drops layers whose filler nozzle cannot lay down the base layer height
        // (WipeTower::plan_tower_ladder()). Such a layer carries no result, and its tool changes go without it.
        if (m_tool_changes[m_layer_idx].empty())
            return true;

        bool   ignore_sparse = wipe_tower_layer_is_combined_away(m_tool_changes[m_layer_idx]);
        if (m_sparse_layers_skipped)
            ignore_sparse = wipe_tower_layer_is_sparse(m_tool_changes[m_layer_idx]);

        if ((m_enable_timelapse_print || m_enable_wrapping_detection) && m_is_first_print) {
            return false;
        }

        if (gcodegen.writer().need_toolchange(extruder_id) || finish_layer) {
            if (!(size_t(m_tool_change_idx) < m_tool_changes[m_layer_idx].size()))
                throw Slic3r::RuntimeError(_(L("Wipe tower generation failed, possibly due to empty first layer.")));

            if (!ignore_sparse) {
                return false;
            }
        }

        return true;
    }

    // Print is finished. Now it remains to unload the filament safely with ramming over the wipe tower.
    std::string WipeTowerIntegration::finalize(GCode &gcodegen)
    {
        std::string gcode;
        if (gcodegen.purge_tower().has_final_purge() && !m_final_purge.gcode.empty()) {
            if (std::abs(gcodegen.writer().get_position().z() - m_final_purge.print_z) > EPSILON)
                gcode += gcodegen.change_layer(m_final_purge.print_z);
            gcode += append_tcr2(gcodegen, m_final_purge, -1);
        }

        return gcode;
    }

    const std::vector<std::string> ColorPrintColors::Colors = { "#C0392B", "#E67E22", "#F1C40F", "#27AE60", "#1ABC9C", "#2980B9", "#9B59B6" };

#define EXTRUDER_CONFIG(OPT) m_config.OPT.get_at(m_writer.filament()->extruder_id())
#define FILAMENT_CONFIG(OPT) m_config.OPT.get_at(get_filament_config_index(m_writer.filament()->id()))
#define NOZZLE_CONFIG(OPT) m_config.OPT.get_at(get_nozzle_config_index(m_writer.filament()->id()))
// Speed of FEATURE (FEATURE_speed, or FEATURE_volumetric_flow with volumetric speeds) for a path of the given flow.
#define FEATURE_SPEED(FEATURE, MM3_PER_MM) feature_speed(NOZZLE_CONFIG(FEATURE##_speed), m_config.FEATURE##_volumetric_flow, MM3_PER_MM)

void GCode::PlaceholderParserIntegration::reset()
{
    this->failed_templates.clear();
    this->output_config.clear();
    this->opt_position = nullptr;
    this->opt_zhop      = nullptr;
    this->opt_e_position = nullptr;
    this->opt_e_retracted = nullptr;
    this->opt_e_restart_extra = nullptr;
    this->opt_extruded_volume = nullptr;
    this->opt_extruded_weight = nullptr;
    this->opt_extruded_volume_total = nullptr;
    this->opt_extruded_weight_total = nullptr;
    this->num_extruders = 0;
    this->position.clear();
    this->e_position.clear();
    this->e_retracted.clear();
    this->e_restart_extra.clear();
}

void GCode::PlaceholderParserIntegration::init(const GCodeWriter &writer)
{
    this->reset();
    const std::vector<Extruder> &extruders = writer.extruders();
    if (! extruders.empty()) {
        this->num_extruders = extruders.back().id() + 1;
        this->e_retracted.assign(MAXIMUM_EXTRUDER_NUMBER, 0);
        this->e_restart_extra.assign(MAXIMUM_EXTRUDER_NUMBER, 0);
        this->opt_e_retracted = new ConfigOptionFloats(e_retracted);
        this->opt_e_restart_extra = new ConfigOptionFloats(e_restart_extra);
        this->output_config.set_key_value("e_retracted", this->opt_e_retracted);
        this->output_config.set_key_value("e_restart_extra", this->opt_e_restart_extra);
        if (! writer.config.use_relative_e_distances) {
            e_position.assign(MAXIMUM_EXTRUDER_NUMBER, 0);
            opt_e_position = new ConfigOptionFloats(e_position);
            this->output_config.set_key_value("e_position", opt_e_position);
        }
    }
    this->opt_extruded_volume = new ConfigOptionFloats(this->num_extruders, 0.f);
    this->opt_extruded_weight = new ConfigOptionFloats(this->num_extruders, 0.f);
    this->opt_extruded_volume_total = new ConfigOptionFloat(0.f);
    this->opt_extruded_weight_total = new ConfigOptionFloat(0.f);
    this->parser.set("extruded_volume", this->opt_extruded_volume);
    this->parser.set("extruded_weight", this->opt_extruded_weight);
    this->parser.set("extruded_volume_total", this->opt_extruded_volume_total);
    this->parser.set("extruded_weight_total", this->opt_extruded_weight_total);

    // Reserve buffer for current position.
    this->position.assign(3, 0);
    this->opt_position = new ConfigOptionFloats(this->position);
    this->output_config.set_key_value("position", this->opt_position);
    // Store zhop variable into the parser itself, it is a read-only variable to the script.
    this->opt_zhop = new ConfigOptionFloat(writer.get_zhop());
    this->parser.set("zhop", this->opt_zhop);
}

void GCode::PlaceholderParserIntegration::update_from_gcodewriter(const GCodeWriter &writer)
{
    memcpy(this->position.data(), writer.get_position().data(), sizeof(double) * 3);
    this->opt_position->values = this->position;
    this->opt_zhop->value = writer.get_zhop();

    if (this->num_extruders > 0) {
        const std::vector<Extruder> &extruders = writer.extruders();
        assert(! extruders.empty() && num_extruders == extruders.back().id() + 1);
        this->e_retracted.assign(MAXIMUM_EXTRUDER_NUMBER, 0);
        this->e_restart_extra.assign(MAXIMUM_EXTRUDER_NUMBER, 0);
        this->opt_extruded_volume->values.assign(num_extruders, 0);
        this->opt_extruded_weight->values.assign(num_extruders, 0);
        double total_volume = 0.;
        double total_weight = 0.;
        for (const Extruder &e : extruders) {
            this->e_retracted[e.id()]     = e.retracted();
            this->e_restart_extra[e.id()] = e.restart_extra();
            double v = e.extruded_volume();
            double w = v * e.filament_density() * 0.001;
            this->opt_extruded_volume->values[e.id()] = v;
            this->opt_extruded_weight->values[e.id()] = w;
            total_volume += v;
            total_weight += w;
        }
        opt_extruded_volume_total->value = total_volume;
        opt_extruded_weight_total->value = total_weight;
        opt_e_retracted->values = this->e_retracted;
        opt_e_restart_extra->values = this->e_restart_extra;
        if (! writer.config.use_relative_e_distances) {
            this->e_position.assign(MAXIMUM_EXTRUDER_NUMBER, 0);
            for (const Extruder &e : extruders)
                this->e_position[e.id()] = e.position();
            this->opt_e_position->values = this->e_position;
        }
    }
}

// Throw if any of the output vector variables were resized by the script.
void GCode::PlaceholderParserIntegration::validate_output_vector_variables()
{
    if (this->opt_position->values.size() != 3)
        throw Slic3r::RuntimeError("\"position\" output variable must not be resized by the script.");
    if (this->num_extruders > 0) {
        if (this->opt_e_position && this->opt_e_position->values.size() != MAXIMUM_EXTRUDER_NUMBER)
            throw Slic3r::RuntimeError("\"e_position\" output variable must not be resized by the script.");
        if (this->opt_e_retracted->values.size() != MAXIMUM_EXTRUDER_NUMBER)
            throw Slic3r::RuntimeError("\"e_retracted\" output variable must not be resized by the script.");
        if (this->opt_e_restart_extra->values.size() != MAXIMUM_EXTRUDER_NUMBER)
            throw Slic3r::RuntimeError("\"e_restart_extra\" output variable must not be resized by the script.");
    }
}

// Collect pairs of object_layer + support_layer sorted by print_z.
// object_layer & support_layer are considered to be on the same print_z, if they are not further than EPSILON.
// Belt printers: whether an object layer writes anything, its own extrusions or a belt
// brim band riding on it.  Shared by collect_layers_to_print() (which drops the layers
// that do not) and the layer count.
static bool belt_object_layer_prints_something(const PrintObject &object, const Layer &layer)
{
    if (layer.has_extrusions())
        return true;
    if (object.has_belt_brim()) {
        const auto  &by_layer = object.belt_brim_by_layer();
        const size_t id       = layer.id();
        if (id < by_layer.size() && ! by_layer[id].empty())
            return true;
    }
    return false;
}

std::vector<GCode::LayerToPrint> GCode::collect_layers_to_print(const PrintObject& object, bool skip_empty_first_layer)
{
    std::vector<GCode::LayerToPrint> layers_to_print;
    layers_to_print.reserve(object.layers().size() + object.support_layers().size());

    /*
    // Calculate a minimum support layer height as a minimum over all extruders, but not smaller than 10um.
    // This is the same logic as in support generator.
    //FIXME should we use the printing extruders instead?
    double gap_over_supports = object.config().support_top_z_distance;
    // FIXME should we test object.config().support_material_synchronize_layers ? Currently the support layers are synchronized with object layers iff soluble supports.
    assert(!object.has_support() || gap_over_supports != 0. || object.config().support_material_synchronize_layers);
    if (gap_over_supports != 0.) {
        gap_over_supports = std::max(0., gap_over_supports);
        // Not a soluble support,
        double support_layer_height_min = 1000000.;
        for (auto lh : object.print()->config().min_layer_height.values)
            support_layer_height_min = std::min(support_layer_height_min, std::max(0.01, lh));
        gap_over_supports += support_layer_height_min;
    }*/

    std::vector<std::pair<double, double>> warning_ranges;

    // Pair the object layers with the support layers by z.
    //
    // Belt printers add a third stream: brim apron bands, which sit on the belt AHEAD of
    // the part and so print below the object's first layer.  They are merged here rather
    // than pushed as standalone records, because a band's print_z can coincide with a
    // support layer of this same object - and the print-wide merge downstream keeps only
    // one record per object per z, so a standalone band would be silently overwritten.
    size_t idx_object_layer = 0;
    size_t idx_support_layer = 0;
    size_t idx_brim_band = 0;
    const auto &brim_bands = object.belt_brim_prologue();   // ordered by ascending print_z
    const LayerToPrint* last_extrusion_layer = nullptr;
    size_t last_extrusion_layer_idx = 0;
    // Multi-diameter (after Bambu Studio 2.9.2): a merged first band leaves its lower grid layers empty on
    // purpose and extrudes on the band top, so the first actual extrusion is validated instead of layer 0.
    const bool multi_diameter = object.print()->uses_multiple_nozzle_diameters();
    // Layer height the support gaps are rounded to. A multi-diameter plate printing with a single diameter is
    // sliced at that nozzle's layer height, not the preset's, and its gaps were rounded to that height.
    const double gap_layer_height = object.print()->single_diameter_layering_nozzle() > EPSILON ?
        object.slicing_parameters().layer_height : object.config().layer_height.value;
    // A first band of the walls rests on the bed. Fill of another nozzle, in bands of its own, may then extrude
    // before the walls do, on a layer the walls leave to their band top.
    const bool has_adaptive_first_band = multi_diameter && std::any_of(
        object.layers().begin(), object.layers().end(),
        [](const Layer *layer) {
            return std::any_of(layer->regions().begin(), layer->regions().end(), [](const LayerRegion *region) {
                return std::any_of(region->adaptive_merge_patches.begin(), region->adaptive_merge_patches.end(),
                    [](const AdaptiveMergePatch &patch) { return patch.group_top && patch.bottom_idx == 0 && ! patch.area().empty(); });
            });
        });
    bool initial_extrusion_validated = has_adaptive_first_band;
    while (idx_object_layer < object.layers().size() || idx_support_layer < object.support_layers().size()
        || idx_brim_band < brim_bands.size()) {
        LayerToPrint layer_to_print;
        double print_z_min = std::numeric_limits<double>::max();
        if (idx_object_layer < object.layers().size()) {
            layer_to_print.object_layer = object.layers()[idx_object_layer++];
            print_z_min = std::min(print_z_min, layer_to_print.object_layer->print_z);
        }

        if (idx_support_layer < object.support_layers().size()) {
            layer_to_print.support_layer = object.support_layers()[idx_support_layer++];
            print_z_min = std::min(print_z_min, layer_to_print.support_layer->print_z);
        }

        if (idx_brim_band < brim_bands.size()) {
            layer_to_print.belt_brim_band = &brim_bands[idx_brim_band++];
            print_z_min = std::min(print_z_min, layer_to_print.belt_brim_band->print_z);
        }

        if (layer_to_print.object_layer && layer_to_print.object_layer->print_z > print_z_min + EPSILON) {
            layer_to_print.object_layer = nullptr;
            --idx_object_layer;
        }

        if (layer_to_print.support_layer && layer_to_print.support_layer->print_z > print_z_min + EPSILON) {
            layer_to_print.support_layer = nullptr;
            --idx_support_layer;
        }

        if (layer_to_print.belt_brim_band && layer_to_print.belt_brim_band->print_z > print_z_min + EPSILON) {
            layer_to_print.belt_brim_band = nullptr;
            --idx_brim_band;
        }

        // Rack grid steps still drive cooling, layer changes and the prime tower even when a
        // later band owns their model extrusion. Explicit height grids only emit occupied steps.
        if ((!multi_diameter || has_extruder_layer_heights(object)) && layer_to_print.object_layer != nullptr && layer_to_print.support_layer == nullptr && layer_to_print.belt_brim_band == nullptr &&
            layer_to_print.object_layer->is_adaptive_merged_out())
            continue;

        layer_to_print.original_object = &object;
        layers_to_print.push_back(layer_to_print);

        bool has_extrusions = (layer_to_print.object_layer && layer_to_print.object_layer->has_extrusions())
            || (layer_to_print.support_layer && layer_to_print.support_layer->has_extrusions())
            || (layer_to_print.belt_brim_band && ! layer_to_print.belt_brim_band->fills.empty());

        // Check that there are extrusions on the very first layer. The case with empty
        // first layer may result in skirt/brim in the air and maybe other issues.
        // Skip this check for belt printers.  The shear transform tilts the
        // model so the first horizontal layer plane intersects only a thin
        // sliver of the model (width ≈ first_layer_height / shear_factor).
        // This sliver is often narrower than the nozzle diameter, producing
        // zero perimeters and an empty first layer — which is expected, not
        // an error.  In global shear mode the object may also start above
        // Z=0 on the tilted belt surface.
        if (layers_to_print.size() == 1u && !multi_diameter) {
            if (!has_extrusions && !skip_empty_first_layer)
                throw Slic3r::SlicingError(_(L("One object has an empty first layer and can't be printed. Please Cut the bottom or enable supports.")), object.id().id);
        }
        if (multi_diameter && has_extrusions && !initial_extrusion_validated) {
            bool reaches_initial_substrate = layer_to_print.support_layer != nullptr && layer_to_print.support_layer->has_extrusions();
            if (const Layer *first = layer_to_print.object_layer; first != nullptr) {
                const double object_base_z = object.layers().front()->bottom_z();
                reaches_initial_substrate |= first->print_z - first->effective_print_height() <= object_base_z + EPSILON;
            }
            if (!reaches_initial_substrate && !skip_empty_first_layer)
                throw Slic3r::SlicingError(_(L("One object has an empty first layer and can't be printed. Please Cut the bottom or enable supports.")), object.id().id);
            initial_extrusion_validated = true;
        }

        // In case there are extrusions on this layer, check there is a layer to lay it on.
        if ((layer_to_print.object_layer && layer_to_print.object_layer->has_extrusions())
            // Allow empty support layers, as the support generator may produce no extrusions for non-empty support regions.
            || (layer_to_print.support_layer /* && layer_to_print.support_layer->has_extrusions() */)) {
            double top_cd = object.config().support_top_z_distance;
            double bottom_cd = object.config().support_bottom_z_distance == 0. ? top_cd : object.config().support_bottom_z_distance;
            //if (!object.print()->config().independent_support_layer_height)
            { // the actual support gap may be larger than the configured one due to rounding to layer height for organic support, regardless of independent support layer height
                top_cd    = std::ceil(top_cd / gap_layer_height) * gap_layer_height;
                bottom_cd = std::ceil(bottom_cd / gap_layer_height) * gap_layer_height;
            }
            double extra_gap = (layer_to_print.support_layer ? bottom_cd : top_cd);

            // raft contact distance should not trigger any warning
            if (last_extrusion_layer && last_extrusion_layer->support_layer) {
                double raft_gap = object.config().raft_contact_distance.value;
                //if (!object.print()->config().independent_support_layer_height)
                {
                    raft_gap = std::ceil(raft_gap / gap_layer_height) * gap_layer_height;
                }
                extra_gap = std::max(extra_gap, object.config().raft_contact_distance.value);
            }
            // Multi nozzle diameter: use the Z span this printed layer actually covers. On a band's group top the
            // core is extruded at the band's height, so the merged-out layers below carry no extrusions on purpose.
            const bool per_tool = has_extruder_layer_heights(object);
            const double previous_z = last_extrusion_layer ? last_extrusion_layer->print_z() : 0.;
            double span = per_tool ? layer_to_print.layer()->effective_print_height() : layer_to_print.layer()->height;
            const double required_span = layer_to_print.print_z() - previous_z - std::max(0., extra_gap);
            // A support layer stores the minimum height of all regions sharing its Z. Before reporting
            // a gap, check whether a thicker support or raft path actually reaches the previous layer.
            if (per_tool && layer_to_print.support_layer && required_span > span + 2. * EPSILON)
                for_each_extrusion_path(layer_to_print.support_layer->support_fills, [&span](const ExtrusionPath &path) {
                    span = std::max(span, double(path.height));
                });
            // Negative support_contact_z is not taken into account, it can result in false positives in cases

            // Multi-diameter: the Z span above may still be too short when the band top prints something else
            // than the merged core (a bridge keeps its own layer height). A gap made up exclusively of
            // merged-out layers is covered by the merged extrusion of a band top above them, not a real gap.
            bool merged_out_in_between = false;
            if (multi_diameter && last_extrusion_layer != nullptr && last_extrusion_layer_idx + 2 <= layers_to_print.size() - 1) {
                merged_out_in_between = true;
                for (size_t idx = last_extrusion_layer_idx + 1; idx + 1 < layers_to_print.size(); ++idx) {
                    const Layer *in_between = layers_to_print[idx].object_layer;
                    if (in_between == nullptr || ! in_between->is_adaptive_merged_out()) {
                        merged_out_in_between = false;
                        break;
                    }
                }
            }

            if (has_extrusions && required_span > span + 2. * EPSILON && ! merged_out_in_between) {
                // Belt printers: a *leading* empty range (no prior extrusion layer, so the
                // gap starts at Z=0) is not a floating object — it is just the belt lead-in.
                // The part rests on the conveyor as it advances, so the first material can
                // legitimately appear well above Z=0. This empty-layer check assumes a fixed
                // bed, where material with nothing below it is unprintable; that assumption
                // does not hold on a belt for the lead-in. Suppress only this leading case,
                // and keep flagging genuine *internal* gaps (which on a belt may still be an
                // over-angle overhang that would print into air).
                const bool belt_leading_gap = object.print()->config().belt_printer.value
                                           && last_extrusion_layer == nullptr;
                if (!belt_leading_gap)
                    warning_ranges.emplace_back(std::make_pair((last_extrusion_layer ? last_extrusion_layer->print_z() : 0.), layers_to_print.back().print_z()));
            }
        }
        // Remember last layer with extrusions.
        if (has_extrusions) {
            last_extrusion_layer = &layers_to_print.back();
            last_extrusion_layer_idx = layers_to_print.size() - 1;
        }
    }
    if (multi_diameter && !initial_extrusion_validated && !skip_empty_first_layer && !object.layers().empty())
        throw Slic3r::SlicingError(_(L("One object has an empty first layer and can't be printed. Please Cut the bottom or enable supports.")), object.id().id);

    // ORCA-Belt: objects print at their position along the belt, so the first
    // extrusions legitimately start far above Z=0. Drop the spurious
    // "empty layers from the bed" range while keeping genuine mid-print gaps.
    if (skip_empty_first_layer && !warning_ranges.empty() && warning_ranges.front().first == 0.)
        warning_ranges.erase(warning_ranges.begin());

    if (! warning_ranges.empty()) {
        std::string warning;
        size_t i = 0;
        for (i = 0; i < std::min(warning_ranges.size(), size_t(5)); ++i)
            warning += Slic3r::format(_(L("The object has empty layers between %1% and %2% and can\u2019t be printed.")),
                                      warning_ranges[i].first, warning_ranges[i].second) + "\n";
        warning += Slic3r::format(_(L("Object: %1%")), object.model_object()->name) + "\n"
            + _(L("Parts of the object at these heights may be too thin or the object may have a faulty mesh."));

        const_cast<Print*>(object.print())->active_step_add_warning(
            PrintStateBase::WarningLevel::CRITICAL, warning, PrintStateBase::SlicingEmptyGcodeLayers);
    }

    // Belt printers: drop the layers that print nothing at all.  An object's slicing
    // frame starts at the belt below its leading end, so its first layers are empty,
    // and with several objects along the belt those empty layers fall between other
    // objects' printing layers.  A layer change with no moves is noise in the file, and
    // the preview (libvgcode) numbers its layers from the moves it sees, so a gap folds
    // every later layer into the one before it.  Both print sequences collect their
    // layers here, so neither writes such a layer.
    if (object.print()->config().belt_printer.value)
        layers_to_print.erase(
            std::remove_if(layers_to_print.begin(), layers_to_print.end(), [&object](const LayerToPrint &ltp) {
                return ! ((ltp.object_layer != nullptr && belt_object_layer_prints_something(object, *ltp.object_layer)) ||
                          (ltp.support_layer != nullptr && ltp.support_layer->has_extrusions()) ||
                          (ltp.belt_brim_band != nullptr && ! ltp.belt_brim_band->fills.empty()));
            }),
            layers_to_print.end());

    return layers_to_print;
}

// Prepare for non-sequential printing of multiple objects: Support resp. object layers with nearly identical print_z
// will be printed for  all objects at once.
// Return a list of <print_z, per object LayerToPrint> items.
std::vector<std::pair<coordf_t, std::vector<GCode::LayerToPrint>>> GCode::collect_layers_to_print(const Print& print)
{
    struct OrderingItem {
        coordf_t    print_z;
        size_t      object_idx;
        size_t      layer_idx;
    };

    std::vector<std::vector<LayerToPrint>>  per_object(print.objects().size(), std::vector<LayerToPrint>());
    std::vector<OrderingItem>               ordering;

    std::vector<Slic3r::SlicingError> errors;

    for (size_t i = 0; i < print.objects().size(); ++i) {
        try {
            per_object[i] = collect_layers_to_print(*print.objects()[i], print.config().belt_printer.value);
        } catch (const Slic3r::SlicingError &e) {
            errors.push_back(e);
            continue;
        }
        // On a belt an object may be left without a layer to print at all.
        if (per_object[i].empty())
            continue;
        OrderingItem ordering_item;
        ordering_item.object_idx = i;
        ordering.reserve(ordering.size() + per_object[i].size());
        const LayerToPrint& front = per_object[i].front();
        for (const LayerToPrint& ltp : per_object[i]) {
            ordering_item.print_z = ltp.print_z();
            ordering_item.layer_idx = &ltp - &front;
            ordering.emplace_back(ordering_item);
        }
    }

    if (!errors.empty()) { throw Slic3r::SlicingErrors(errors); }

    std::sort(ordering.begin(), ordering.end(), [](const OrderingItem& oi1, const OrderingItem& oi2) { return oi1.print_z < oi2.print_z; });

    std::vector<std::pair<coordf_t, std::vector<LayerToPrint>>> layers_to_print;

    // Merge numerically very close Z values.
    for (size_t i = 0; i < ordering.size();) {
        // Find the last layer with roughly the same print_z.
        size_t j = i + 1;
        coordf_t zmax = ordering[i].print_z + EPSILON;
        for (; j < ordering.size() && ordering[j].print_z <= zmax; ++j);
        // Merge into layers_to_print.
        std::pair<coordf_t, std::vector<LayerToPrint>> merged;
        // Assign an average print_z to the set of layers with nearly equal print_z.
        merged.first = 0.5 * (ordering[i].print_z + ordering[j - 1].print_z);
        merged.second.assign(print.objects().size(), LayerToPrint());
        for (; i < j; ++i) {
            const OrderingItem& oi = ordering[i];
            assert(merged.second[oi.object_idx].layer() == nullptr);
            merged.second[oi.object_idx] = std::move(per_object[oi.object_idx][oi.layer_idx]);
        }
        layers_to_print.emplace_back(std::move(merged));
    }

    return layers_to_print;
}

// free functions called by GCode::do_export()
namespace DoExport {
//    static void update_print_estimated_times_stats(const GCodeProcessor& processor, PrintStatistics& print_statistics)
//    {
//        const GCodeProcessorResult& result = processor.get_result();
//        print_statistics.estimated_normal_print_time = get_short_time_dhms(result.print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time);
//        print_statistics.estimated_silent_print_time = processor.is_stealth_time_estimator_enabled() ?
//            get_short_time_dhms(result.print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Stealth)].time) : "N/A";
//    }

    static void update_print_estimated_stats(const GCodeProcessor& processor, const std::vector<Extruder>& extruders, PrintStatistics& print_statistics, const PrintConfig& config)
    {
        const GCodeProcessorResult& result = processor.get_result();
        double normal_print_time = result.print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)].time;
        print_statistics.estimated_normal_print_time = get_short_time_dhms(normal_print_time);
        // Not "N/A" without a silent mode: a file name can contain this, and the slash would start a folder.
        print_statistics.estimated_silent_print_time = processor.is_stealth_time_estimator_enabled() ?
            get_short_time_dhms(result.print_statistics.modes[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Stealth)].time) : get_short_time_dhms(0);

        // update filament statictics
        double total_extruded_volume = 0.0;
        double total_used_filament   = 0.0;
        double total_weight          = 0.0;
        double total_cost            = 0.0;

        for (auto volume : result.print_statistics.total_volumes_per_extruder) {
            total_extruded_volume += volume.second;

            size_t extruder_id = volume.first;
            auto extruder = std::find_if(extruders.begin(), extruders.end(), [extruder_id](const Extruder& extr) {return extr.id() == extruder_id; });
            if (extruder == extruders.end())
                continue;

            double s = PI * sqr(0.5* extruder->filament_diameter());
            double weight = volume.second * extruder->filament_density() * 0.001;
            total_used_filament += volume.second/s;
            total_weight        += weight;
            total_cost          += weight * extruder->filament_cost() * 0.001;
        }

        total_cost += config.time_cost.getFloat() * (normal_print_time/3600.0);

        print_statistics.total_extruded_volume = total_extruded_volume;
        print_statistics.total_used_filament   = total_used_filament;
        print_statistics.total_weight          = total_weight;
        print_statistics.total_cost            = total_cost;

        print_statistics.filament_stats = result.print_statistics.model_volumes_per_extruder;
    }

    // if any reserved keyword is found, returns a std::vector containing the first MAX_COUNT keywords found
    // into pairs containing:
    // first: source
    // second: keyword
    // to be shown in the warning notification
    // The returned vector is empty if no keyword has been found
    static std::vector<std::pair<std::string, std::string>> validate_custom_gcode(const Print& print) {
        static const unsigned int MAX_TAGS_COUNT = 5;
        std::vector<std::pair<std::string, std::string>> ret;

        auto check = [&ret, is_bbl_printer = print.is_BBL_printer()](const std::string& source, const std::string& gcode) {
            std::vector<std::string> tags;
            if (GCodeProcessor::contains_reserved_tags(gcode, MAX_TAGS_COUNT, tags, is_bbl_printer)) {
                if (!tags.empty()) {
                    size_t i = 0;
                    while (ret.size() < MAX_TAGS_COUNT && i < tags.size()) {
                        ret.push_back({ source, tags[i] });
                        ++i;
                    }
                }
            }
        };

        const GCodeConfig& config = print.config();
        check(_(L("Machine start G-code")), config.machine_start_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Machine end G-code")), config.machine_end_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Before layer change G-code")), config.before_layer_change_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Layer change G-code")), config.layer_change_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Timelapse G-code")), config.time_lapse_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Timelapse G-code")), config.wrapping_detection_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Change filament G-code")), config.change_filament_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Printing by object G-code")), config.printing_by_object_gcode.value);
        //if (ret.size() < MAX_TAGS_COUNT) check(_(L("Color Change G-code")), config.color_change_gcode.value);
        //Orca
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Change extrusion role G-code")), config.change_extrusion_role_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Process change extrusion role G-code")), config.process_change_extrusion_role_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Pause G-code")), config.machine_pause_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) check(_(L("Template Custom G-code")), config.template_custom_gcode.value);
        if (ret.size() < MAX_TAGS_COUNT) {
            for (const std::string& value : config.filament_start_gcode.values) {
                check(_(L("Filament start G-code")), value);
                if (ret.size() == MAX_TAGS_COUNT)
                    break;
            }
        }
        if (ret.size() < MAX_TAGS_COUNT) {
            for (const std::string& value : config.filament_end_gcode.values) {
                check(_(L("Filament end G-code")), value);
                if (ret.size() == MAX_TAGS_COUNT)
                    break;
            }
        }
        if (ret.size() < MAX_TAGS_COUNT) {
            for (const std::string& value : config.filament_change_extrusion_role_gcode.values) {
                check(_(L("Filament change extrusion role G-code")), value);
                if (ret.size() == MAX_TAGS_COUNT)
                    break;
            }
        }
        //BBS: no custom_gcode_per_print_z, don't need to check
        //if (ret.size() < MAX_TAGS_COUNT) {
        //    const CustomGCode::Info& custom_gcode_per_print_z = print.model().custom_gcode_per_print_z;
        //    for (const auto& gcode : custom_gcode_per_print_z.gcodes) {
        //        check(_(L("Custom G-code")), gcode.extra);
        //        if (ret.size() == MAX_TAGS_COUNT)
        //            break;
        //    }
        //}

        return ret;
    }
} // namespace DoExport

bool GCode::is_BBL_Printer()
{
    if (m_curr_print)
        return m_curr_print->is_BBL_printer();
    return false;
}

WipeTowerType GCode::wipe_tower_type()
{
    if (m_curr_print)
        return m_curr_print->wipe_tower_type();
    return WipeTowerType::Type2;
}

const PurgeTower &GCode::purge_tower() { return Slic3r::purge_tower(wipe_tower_type()); }

// Numbers the object instances and the connected bodies of the instances of several, for the processor to find those an
// extrusion lies in.
static void set_mass_locator(GCodeProcessor &processor, const Print &print)
{
    struct Object
    {
        const PrintObject    *object;
        int                   first_instance;
        // No bodies for an object of one.
        size_t                bodies_count;
        int                   first_body;
        std::vector<coordf_t> print_zs;
        // Per layer, the body of each island and a locator whose boxes are widened for walls reaching past them.
        std::vector<std::vector<size_t>> bodies;
        std::vector<IslandLocator>       islands;
        // Per instance, whether its widened box reaches another's, so that the box of an island proves nothing.
        std::vector<bool> crowded;
    };
    std::vector<Object>                           objects;
    std::vector<GCodeProcessorResult::ObjectMass> object_masses;
    int                                           bodies_total = 0;
    for (const PrintObject *object : print.objects()) {
        const auto layers = object->layers();
        if (layers.empty())
            continue;
        // Bodies for assemblies only, as the Prepare tab counts them: those separated infills found, if it needed them.
        const ModelVolumePtrs &volumes  = object->model_object()->volumes;
        const bool             assembly = std::count_if(volumes.begin(), volumes.end(), [](const ModelVolume *v) { return v->is_model_part(); }) > 1 ||
                              std::any_of(volumes.begin(), volumes.end(), [](const ModelVolume *v) { return v->is_negative_volume(); });
        size_t                           count = 0;
        std::vector<std::vector<size_t>> bodies;
        if (assembly) {
            count = object->separated_body_bboxes().size();
            if (count > 0 && std::all_of(layers.begin(), layers.end(), [](const Layer *l) { return l->lslices_separated_component_ids.size() == l->lslices.size(); }))
                for (const Layer *layer : layers)
                    bodies.emplace_back(layer->lslices_separated_component_ids);
            else {
                std::vector<const ExPolygons *> islands;
                for (const Layer *layer : layers)
                    islands.emplace_back(&layer->lslices);
                bodies = connected_bodies(islands, count);
            }
        }
        if (count < 2) {
            count = 0;
            bodies.assign(layers.size(), {});
        }
        Object &o = objects.emplace_back(Object{ object, int(object_masses.size()), count, bodies_total, {}, std::move(bodies), {}, {} });
        object_masses.resize(object_masses.size() + object->instances().size());
        const ModelInstancePtrs &model_instances = object->model_object()->instances;
        for (size_t instance = 0; instance < object->instances().size(); ++instance) {
            GCodeProcessorResult::ObjectMass &mass = object_masses[o.first_instance + instance];
            mass.assembly                          = assembly;
            mass.name                              = object->model_object()->name;
            // Copies of another rotation or scale slice as objects of their own, so number them in the model object.
            mass.instance = int(std::find(model_instances.begin(), model_instances.end(), object->instances()[instance].model_instance) -
                                model_instances.begin());
        }
        bodies_total += int(count * object->instances().size());
        // Without bodies only the instance matters, which any island box of an instance no other reaches proves. The
        // islands of crowded instances are tested strictly anyway.
        for (const Layer *layer : layers) {
            o.print_zs.emplace_back(layer->print_z);
            o.islands.emplace_back(layer->lslices, scaled<coord_t>(1.), o.bodies_count > 0);
        }
    }
    if (objects.empty())
        return;
    std::vector<BoundingBox> boxes;
    for (const Object &o : objects) {
        BoundingBox box;
        for (const IslandLocator &islands : o.islands)
            for (const BoundingBox &island : islands.boxes())
                box.merge(island);
        for (const PrintInstance &instance : o.object->instances()) {
            BoundingBox &moved = boxes.emplace_back(box);
            moved.translate(instance.shift);
        }
    }
    for (Object &o : objects)
        for (size_t instance = 0; instance < o.object->instances().size(); ++instance) {
            const size_t i = o.first_instance + instance;
            o.crowded.emplace_back(false);
            for (size_t j = 0; j < boxes.size() && !o.crowded.back(); ++j)
                o.crowded.back() = j != i && boxes[i].overlap(boxes[j]);
        }

    struct Hit
    {
        size_t object{ 0 }, instance{ 0 }, layer{ 0 }, island{ 0 };
    };
    auto locate = [objects = std::move(objects), footprints = std::move(boxes),
                   last = std::optional<Hit>()](const Vec3d &point, bool support) mutable -> GCodeProcessor::MassLocation {
        // Supports stand below and around their object: the instance whose footprint holds the point, the one whose center
        // is nearest among several, else the nearest footprint.
        if (support) {
            const Point p(scaled(point.x()), scaled(point.y()));
            int         found  = -1;
            bool        inside = false;
            double      best   = std::numeric_limits<double>::max();
            for (size_t i = 0; i < footprints.size(); ++i) {
                const BoundingBox &box = footprints[i];
                const double       gap = Point((box.min - p).cwiseMax(p - box.max).cwiseMax(0)).cast<double>().squaredNorm();
                const bool         in  = gap == 0.;
                const double       d   = in ? (box.center() - p).cast<double>().squaredNorm() : gap;
                if ((in && !inside) || (in == inside && d < best)) {
                    found  = int(i);
                    inside = in;
                    best   = d;
                }
            }
            return { found, -1 };
        }
        constexpr double z_tolerance = 0.002;
        const auto       local       = [&point, &objects](size_t object, size_t instance) {
            return Point(Point(scaled(point.x()), scaled(point.y())) - objects[object].object->instances()[instance].shift);
        };
        const auto location = [&objects, &last](const Hit &hit) {
            last            = hit;
            const Object &o = objects[hit.object];
            return GCodeProcessor::MassLocation{ o.first_instance + int(hit.instance),
                                                 o.bodies_count == 0 ? -1 : o.first_body + int(hit.instance * o.bodies_count + o.bodies[hit.layer][hit.island]) };
        };
        // A point lies on the first layer whose print_z is at least its height less the tolerance, as spiral vase rises
        // through each layer. Both paths below pick it alike, as lower_bound does.
        const double z = point.z() - z_tolerance;
        // Extrusions mostly follow each other on one island.
        if (last) {
            const Object &o = objects[last->object];
            if (!(o.print_zs[last->layer] < z) && (last->layer == 0 || o.print_zs[last->layer - 1] < z) &&
                o.islands[last->layer].holds(last->island, local(last->object, last->instance), o.crowded[last->instance]))
                return location(*last);
        }
        // Outside the islands of instances crowding each other, the nearest outline.
        std::optional<Hit> nearest;
        double             distance = std::numeric_limits<double>::max();
        for (size_t object = 0; object < objects.size(); ++object) {
            const Object &o = objects[object];
            const auto    above = std::lower_bound(o.print_zs.begin(), o.print_zs.end(), z);
            if (above == o.print_zs.end())
                continue;
            const size_t layer = size_t(above - o.print_zs.begin());
            for (size_t instance = 0; instance < o.object->instances().size(); ++instance) {
                const auto [island, d] = o.islands[layer].find(local(object, instance), o.crowded[instance]);
                if (island < 0)
                    continue;
                const Hit hit{ object, instance, layer, size_t(island) };
                if (d == 0. || !o.crowded[instance])
                    return location(hit);
                if (d < distance) {
                    distance = d;
                    nearest  = hit;
                }
            }
        }
        return nearest ? location(*nearest) : GCodeProcessor::MassLocation{};
    };
    processor.set_mass_locator(std::move(locate), std::move(object_masses));
}

void GCode::do_export(Print* print, const char* path, GCodeProcessorResult* result, ThumbnailsGeneratorCallback thumbnail_cb)
{
    if (multi_nozzle_diameter_mode_enabled(print->full_print_config()))
        if (const StringObjectException error = print->validate(); !error.string.empty())
            throw SlicingError(error.string);

    PROFILE_CLEAR();

    // BBS
    m_curr_print = print;
    m_overhang_layers_cache.valid = false;
    m_skirt_group_done.clear();
    m_skirt_group_multi_diameter_choice.clear();
    m_layer_grid_subdivision = print->uses_multiple_nozzle_diameters() ? size_t(std::max(1, layer_grid_subdivision(print->full_print_config()))) : 1;
    m_skirt_group_multi_diameter.clear();
    m_pending_start_gcode_position.reset();
    m_exclusion_volume_travel_avoidance.init(print->config(), print->get_plate_origin());

    GCodeWriter::full_gcode_comment = print->config().gcode_comments;
    CNumericLocalesSetter locales_setter;

    // Does the file exist? If so, we hope that it is still valid.
    if (print->is_step_done(psGCodeExport) && boost::filesystem::exists(boost::filesystem::path(path)))
        return;

    BOOST_LOG_TRIVIAL(info) << boost::format("Will export G-code to %1% soon")%path;

    m_processor.set_machine(print->machine());
    m_writer.set_is_bbl_machine(print->is_BBL_printer());
    print->set_started(psGCodeExport);

    {
        LifecycleEventContext ctx;
        ctx.id = std::to_string(print->model().id().id);
        ctx.name = print->get_model_name();
        ctx.code = LifecycleEvtCode::Ok;
        ctx.msg  = path;
        ctx.cancellation_check = [print]() { return print->canceled(); };
        fire_lifecycle_event(LifecycleEvent::GCodeExportStarted, ctx);
    }

    // check if any custom gcode contains keywords used by the gcode processor to
    // produce time estimation and gcode toolpaths
    std::vector<std::pair<std::string, std::string>> validation_res = DoExport::validate_custom_gcode(*print);
    if (!validation_res.empty()) {
        std::string reports;
        for (const auto& [source, keyword] : validation_res) {
            reports += source + ": \"" + keyword + "\"\n";
        }
        //print->active_step_add_warning(PrintStateBase::WarningLevel::NON_CRITICAL,
        //    _(L("In the custom G-code were found reserved keywords:")) + "\n" +
        //    reports +
        //    _(L("This may cause problems in g-code visualization and printing time estimation.")));
        std::string temp = "Dangerous keywords in custom Gcode: " + reports + "\nThis may cause problems in g-code visualization and printing time estimation.";
        BOOST_LOG_TRIVIAL(warning) << temp;
    }

    BOOST_LOG_TRIVIAL(info) << "Exporting G-code..." << log_memory_info();

    // Remove the old g-code if it exists.
    boost::nowide::remove(path);

    fs::path file_path(path);
    fs::path folder = file_path.parent_path();
    if (!fs::exists(folder)) {
        fs::create_directory(folder);
        BOOST_LOG_TRIVIAL(error) << "[WARNING]: the parent path " + folder.string() +" is not there, create it!" << std::endl;
    }

    std::string path_tmp(path);
    path_tmp += ".tmp";

    m_processor.initialize(path_tmp);
    m_processor.set_print(print);
    GCodeOutputStream file(boost::nowide::fopen(path_tmp.c_str(), "wb"), m_processor);
    if (! file.is_open()) {
        // TRN %1% is a file path.
        std::string err_msg = Slic3r::format(_(L("G-code export to %1% failed.\nCannot open the file for writing.")), path) + "\n";
        BOOST_LOG_TRIVIAL(error) << err_msg << std::endl;
        if (!fs::exists(folder)) {
            //fs::create_directory(folder);
            // TRN %1% is a folder path.
            std::string add_err_msg = Slic3r::format(_(L("The folder %1% does not exist.")), folder.string());
            BOOST_LOG_TRIVIAL(error) << add_err_msg << std::endl;
            err_msg += add_err_msg;
        }
        {
            LifecycleEventContext ctx;
            ctx.id = std::to_string(print->model().id().id);
            ctx.name = print->get_model_name();
            ctx.code = LifecycleEvtCode::Error;
            ctx.msg  = std::string(path) + "\n" + err_msg;
            ctx.cancellation_check = [print]() { return print->canceled(); };
            fire_lifecycle_event(LifecycleEvent::GCodeExportFinished, ctx);
        }
        throw Slic3r::RuntimeError(err_msg);
    }

    try {
        this->_do_export(*print, file, thumbnail_cb);
        file.flush();
        if (file.is_error()) {
            const std::string os_error = file.last_error();
            file.close();
            boost::nowide::remove(path_tmp.c_str());
            // TRN %1% is a file path.
            throw Slic3r::RuntimeError(Slic3r::format(_(L("G-code export to %1% failed.\nIs the disk full?")), path) + "\n" +
                                       (os_error.empty() ? std::string() : os_error + "\n"));
        }
    } catch (std::exception &ex) {
        // Rethrow on any exception. std::runtime_exception and CanceledException are expected to be thrown.
        // Close and remove the file.
        file.close();
        boost::nowide::remove(path_tmp.c_str());
        {
            LifecycleEventContext ctx;
            ctx.id = std::to_string(print->model().id().id);
            ctx.name = print->get_model_name();
            ctx.code = LifecycleEvtCode::Error;
            ctx.msg  = std::string(path) + "\n" + ex.what();
            ctx.cancellation_check = [print]() { return print->canceled(); };
            fire_lifecycle_event(LifecycleEvent::GCodeExportFinished, ctx);
        }
        throw;
    }
    file.close();

    check_placeholder_parser_failed();

#if ORCA_CHECK_GCODE_PLACEHOLDERS
    if (!m_placeholder_error_messages.empty()){
        std::ostringstream message;
        message << "Some EditGcodeDialog defs were not specified properly. Do so in PrintConfig under SlicingStatesConfigDef:" << std::endl;
        for (const auto& error : m_placeholder_error_messages) {
            message << std::endl << error.first << ": " << std::endl;
            for (const auto& str : error.second)
                message << str << ", ";
            message.seekp(-2, std::ios_base::end);
            message << std::endl;
        }
        throw Slic3r::PlaceholderParserError(message.str());
    }
#endif

    BOOST_LOG_TRIVIAL(debug) << "Start processing gcode, " << log_memory_info();
    // Post-process the G-code to update time stamps.

    m_timelapse_warning_code = 0;
    if (m_config.printer_structure.value == PrinterStructure::psI3 && m_spiral_vase) {
        m_timelapse_warning_code += 1;
    }
    if (m_config.printer_structure.value == PrinterStructure::psI3 && print->config().print_sequence == PrintSequence::ByObject) {
        m_timelapse_warning_code += (1 << 1);
    }
    if (m_config.timelapse_type.value == TimelapseType::tlSmooth && !m_config.enable_prime_tower.value) {
        m_timelapse_warning_code += (1 << 2);
    }
    m_processor.result().timelapse_warning_code = m_timelapse_warning_code;
    m_processor.result().support_traditional_timelapse = m_support_traditional_timelapse;

    bool activate_long_retraction_when_cut = false;
    for (const auto& filament : m_writer.extruders()) {
        size_t fi = get_filament_config_index((int)filament.id());
        activate_long_retraction_when_cut |= (
            m_config.long_retractions_when_cut.get_at(fi)
         && m_config.retraction_distances_when_cut.get_at(fi) > 0
            );
    }

    m_processor.result().long_retraction_when_cut = activate_long_retraction_when_cut;
   
    {   //BBS:check bed and filament compatible
        const ConfigOptionInts *bed_temp_opt = m_config.option<ConfigOptionInts>(get_bed_temp_1st_layer_key(m_config.curr_bed_type));
        std::vector<int> conflict_filament;
        for(auto extruder_id : m_initial_layer_extruders){
            int cur_bed_temp = bed_temp_opt->get_at(extruder_id);
            if (cur_bed_temp == 0) {
                conflict_filament.push_back(extruder_id);
            }
        }

        m_processor.result().filament_printable_reuslt = FilamentPrintableResult(conflict_filament, bed_type_to_gcode_string(m_config.curr_bed_type));
    }
    // check gcode is valid in machine printabele area and multi_extruder printabele area
    int extruder_size = m_print->config().nozzle_diameter.values.size();
    std::vector<Polygons> extruder_unprintable_polys   = m_print->get_extruder_unprintable_polygons();
    Pointfs               plate_printable_area         = m_print->config().printable_area.values;
    Pointfs               wrapping_exclude_area_points = m_print->config().wrapping_exclude_area.values;
    m_processor.check_multi_extruder_gcode_valid(extruder_size, plate_printable_area, m_print->config().printable_height.value, wrapping_exclude_area_points,
                                                 extruder_unprintable_polys, m_print->get_extruder_printable_height(),  m_print->get_filament_maps(),
                                                 m_print->get_physical_unprintable_filaments(m_print->get_slice_used_filaments(false)));

    // Hand the per-filament nozzle grouping to the processor BEFORE finalize, so the
    // pre-heat injector's second pass can resolve filament->nozzle->extruder (get_nozzle_from_id /
    // is_support_dynamic_nozzle_map). Print::_do_export re-assigns it onto the extracted result afterwards
    // (Print.cpp) for the device GUI, but that is too late for the in-finalize injector. Null for
    // single-nozzle prints, where the injector is gated off anyway (enable_pre_heating false).
    m_processor.result().nozzle_group_result = m_print->get_layered_nozzle_group_result();

    m_processor.finalize(true);
    if (m_processor.get_result().exclusion_volume_path_conflict) {
        const int extruder_id = m_processor.get_result().exclusion_volume_conflict_extruder_id;
        std::string warning = extruder_id >= 0 ?
            Slic3r::format(
                // TRN %1% is the extruder number counted from 1.
                _(L("A G-code move intersects a collision volume for extruder %1%. This may cause a printer collision.")),
                std::to_string(extruder_id + 1)) :
            _(L("A G-code move intersects a collision volume. This may cause a printer collision."));
        if (m_processor.get_result().exclusion_volume_conflict_used_unknown_z) {
            warning += "\n" + Slic3r::format(
                _(L("The intersecting move is at G-code line %1%. Its Z position is unknown after homing, so Orca checked it against every height.")),
                std::to_string(m_processor.get_result().exclusion_volume_conflict_gcode_id));
        }
        print->active_step_add_warning(
            PrintStateBase::WarningLevel::CRITICAL,
            warning,
            PrintStateBase::SlicingExclusionVolumeToolpath);
    }
//    DoExport::update_print_estimated_times_stats(m_processor, print->m_print_statistics);
    DoExport::update_print_estimated_stats(m_processor, m_writer.extruders(), print->m_print_statistics, print->config());
    // Printed-mass safety check. Flushed filament leaves the bed, so subtract it
    // from the total to get the mass actually resting on the plate. Gated on machine_max_printed_mass
    // (>0 only for A2L machines), so no existing printer's gcode_check_result changes.
    if (m_print->config().machine_max_printed_mass.value > EPSILON) {
        double mass_on_bed_total = print->m_print_statistics.total_weight;
        for (auto volume : m_processor.get_result().print_statistics.flush_per_filament) {
            size_t extruder_id = volume.first;
            auto   extruder    = std::find_if(m_writer.extruders().begin(), m_writer.extruders().end(), [extruder_id](const Extruder &extr) { return extr.id() == extruder_id; });
            if (extruder == m_writer.extruders().end()) continue;
            mass_on_bed_total -= (volume.second * extruder->filament_density() * 0.001);
        } // flushed weight will not be keeped on the hot bed, exclude it
        if (mass_on_bed_total > m_print->config().machine_max_printed_mass.value) {
            m_processor.result().gcode_check_result.error_code |= (1 << 11); // printed weight over limit
        }
    }
    if (result != nullptr) {
        *result = std::move(m_processor.extract_result());
        // set the filename to the correct value
        result->filename = path;
    }

    //BBS: add some log for error output
    BOOST_LOG_TRIVIAL(debug) << boost::format("Finished processing gcode to %1% ") % path_tmp;

    std::error_code ret = rename_file(path_tmp, path);
    if (ret) {
        {
            LifecycleEventContext ctx;
            ctx.id = std::to_string(print->model().id().id);
            ctx.name = print->get_model_name();
            ctx.code = LifecycleEvtCode::Error;
            ctx.msg  = std::string(path) + "\nFailed to rename the output G-code file: " + ret.message();
            ctx.cancellation_check = [print]() { return print->canceled(); };
            fire_lifecycle_event(LifecycleEvent::GCodeExportFinished, ctx);
        }
        throw Slic3r::RuntimeError(
            // TRN %1% is the temporary file path, %2% the output file path, %3% the system error message.
            Slic3r::format(_(L("Failed to rename the output G-code file from %1% to %2%.\nError: %3%\nIs %1% locked?")),
                           path_tmp, path, ret.message()) + '\n');
    }
    else {
        BOOST_LOG_TRIVIAL(info) << boost::format("rename_file from %1% to %2% successfully")% path_tmp % path;
    }

    BOOST_LOG_TRIVIAL(info) << "Exporting G-code finished" << log_memory_info();
    print->set_done(psGCodeExport);
    trim_process_memory();

    {
        LifecycleEventContext ctx;
        ctx.id = std::to_string(print->model().id().id);
        ctx.name = print->get_model_name();
        ctx.code = LifecycleEvtCode::Ok;
        ctx.msg  = path;
        ctx.cancellation_check = [print]() { return print->canceled(); };
        fire_lifecycle_event(LifecycleEvent::GCodeExportFinished, ctx);
    }

    // Orca: label_object_enabled reflects whether objects are labeled in the g-code (EXCLUDE_OBJECT /
    // M486), which is driven by exclude_object for every printer
    if(result != nullptr)
        result->label_object_enabled = m_enable_exclude_object;
    // Write the profiler measurements to file
    PROFILE_UPDATE();
    PROFILE_OUTPUT(debug_out_path("gcode-export-profile.txt").c_str());
}

// free functions called by GCode::_do_export()
namespace DoExport {
    static void init_gcode_processor(const PrintConfig& config, GCodeProcessor& processor,
                                     const std::shared_ptr<MultiNozzleUtils::NozzleGroupResultBase>& nozzle_group_result = nullptr)
    {
        processor.reset();
        // Slot-resolution context for the streaming replay (reset() just cleared it). This is NOT
        // the post-stream result-field handover at the end of do_export, which must stay after the
        // stream (see m_nozzle_group_result).
        processor.initialize_from_context(nozzle_group_result);
        processor.initialize_result_moves();
        processor.apply_config(config);
        processor.configure_exclusion_volume_path_check(config);
    }

#if 0
	static double autospeed_volumetric_limit(const Print &print)
	{
	    // get the minimum cross-section used in the print
	    std::vector<double> mm3_per_mm;
	    for (auto object : print.objects()) {
	        for (size_t region_id = 0; region_id < object->num_printing_regions(); ++ region_id) {
	            const PrintRegion &region = object->printing_region(region_id);
	            for (auto layer : object->layers()) {
	                const LayerRegion* layerm = layer->regions()[region_id];
	                if (region.config().get_abs_value("inner_wall_speed") == 0 ||
                        // BBS: remove small small_perimeter_speed config, and will absolutely
                        // remove related code if no other issue in the coming release.
	                    //region.config().get_abs_value("small_perimeter_speed") == 0 ||
	                    region.config().outer_wall_speed.value == 0 ||
	                    region.config().get_abs_value("bridge_speed") == 0)
	                    mm3_per_mm.push_back(layerm->perimeters.min_mm3_per_mm());
	                if (region.config().get_abs_value("sparse_infill_speed") == 0 ||
	                    region.config().get_abs_value("internal_solid_infill_speed") == 0 ||
	                    region.config().get_abs_value("top_surface_speed") == 0 ||
                        region.config().get_abs_value("bridge_speed") == 0)
                    {
                        // Minimal volumetric flow should not be calculated over ironing extrusions.
                        // Use following lambda instead of the built-it method.
                        auto min_mm3_per_mm_no_ironing = [](const ExtrusionEntityCollection& eec) -> double {
                            double min = std::numeric_limits<double>::max();
                            for (const ExtrusionEntity* ee : eec.entities)
                                if (ee->role() != erIroning)
                                    min = std::min(min, ee->min_mm3_per_mm());
                            return min;
                        };

                        mm3_per_mm.push_back(min_mm3_per_mm_no_ironing(layerm->fills));
                    }
	            }
	        }
	        if (object->config().get_abs_value("support_speed") == 0 ||
	            object->config().get_abs_value("support_interface_speed") == 0)
	            for (auto layer : object->support_layers())
	                mm3_per_mm.push_back(layer->support_fills.min_mm3_per_mm());
	    }
	    // filter out 0-width segments
	    mm3_per_mm.erase(std::remove_if(mm3_per_mm.begin(), mm3_per_mm.end(), [](double v) { return v < 0.000001; }), mm3_per_mm.end());
	    double volumetric_speed = 0.;
	    if (! mm3_per_mm.empty()) {
	        // In order to honor max_print_speed we need to find a target volumetric
	        // speed that we can use throughout the print. So we define this target
	        // volumetric speed as the volumetric speed produced by printing the
	        // smallest cross-section at the maximum speed: any larger cross-section
	        // will need slower feedrates.
	        volumetric_speed = *std::min_element(mm3_per_mm.begin(), mm3_per_mm.end()) * print.config().max_print_speed.value;
	        // limit such volumetric speed with max_volumetric_speed if set
            //BBS
	        //if (print.config().max_volumetric_speed.value > 0)
	        //    volumetric_speed = std::min(volumetric_speed, print.config().max_volumetric_speed.value);
	    }
	    return volumetric_speed;
	}
#endif

    static void init_ooze_prevention(const Print &print, OozePrevention &ooze_prevention)
	{
	    ooze_prevention.enable = print.config().ooze_prevention.value && ! print.config().single_extruder_multi_material;
	}

    // Count tool/filament changes across the print from the tool ordering. Used as a fallback when no
    // wipe tower populated WipeTowerData::number_of_toolchanges (left at -1). Covers non-sequential
    // prints without a wipe tower (manual swaps, toolchanger/IDEX). Note: sequential (by-object) prints
    // leave print.tool_ordering() empty, so total_toolchanges stays 0 there (unchanged from before).
    static int total_toolchanges_from_ordering(const ToolOrdering &tool_ordering)
    {
        int changes = 0;
        int last    = -1;
        for (const LayerTools &lt : tool_ordering)
            for (unsigned int extruder : lt.extruders) {
                if (last >= 0 && int(extruder) != last)
                    ++ changes;
                last = int(extruder);
            }
        return changes;
    }

    // Total tool changes for the print, preferring the wipe-tower count and falling back to the tool
    // ordering when no wipe tower populated it (number_of_toolchanges < 0).
    static int resolve_total_toolchanges(const WipeTowerData &wipe_tower_data, const ToolOrdering &tool_ordering)
    {
        int changes = wipe_tower_data.number_of_toolchanges;
        if (changes < 0)
            changes = total_toolchanges_from_ordering(tool_ordering);
        return std::max(0, changes);
    }

	// Fill in print_statistics and return formatted string containing filament statistics to be inserted into G-code comment section.
    static std::string update_print_stats_and_format_filament_stats(
        const bool                   has_wipe_tower,
	    const WipeTowerData         &wipe_tower_data,
	    const std::vector<Extruder> &extruders,
		PrintStatistics 		    &print_statistics,
        const ToolOrdering          &tool_ordering)
    {
		std::string filament_stats_string_out;

	    print_statistics.clear();
        print_statistics.total_toolchanges = resolve_total_toolchanges(wipe_tower_data, tool_ordering);
	    if (! extruders.empty()) {
	        std::pair<std::string, unsigned int> out_filament_used_mm ("; filament used [mm] = ", 0);
	        std::pair<std::string, unsigned int> out_filament_used_cm3("; filament used [cm3] = ", 0);
	        std::pair<std::string, unsigned int> out_filament_used_g  ("; filament used [g] = ", 0);
	        std::pair<std::string, unsigned int> out_filament_cost    ("; filament cost = ", 0);
	        for (const Extruder &extruder : extruders) {
	            double used_filament   = extruder.used_filament() + (has_wipe_tower ? wipe_tower_data.used_filament[extruder.id()] : 0.f);
	            double extruded_volume = extruder.extruded_volume() + (has_wipe_tower ? wipe_tower_data.used_filament[extruder.id()] * 2.4052f : 0.f); // assumes 1.75mm filament diameter
	            double filament_weight = extruded_volume * extruder.filament_density() * 0.001;
	            double filament_cost   = filament_weight * extruder.filament_cost()    * 0.001;
                auto append = [&extruder](std::pair<std::string, unsigned int> &dst, const char *tmpl, double value) {
                    assert(is_decimal_separator_point());
	                while (dst.second < extruder.id()) {
	                    // Fill in the non-printing extruders with zeros.
	                    dst.first += (dst.second > 0) ? ", 0" : "0";
	                    ++ dst.second;
	                }
	                if (dst.second > 0)
	                    dst.first += ", ";
	                char buf[64];
					sprintf(buf, tmpl, value);
	                dst.first += buf;
	                ++ dst.second;
	            };
	            append(out_filament_used_mm,  "%.2lf", used_filament);
	            append(out_filament_used_cm3, "%.2lf", extruded_volume * 0.001);
	            if (filament_weight > 0.) {
	                print_statistics.total_weight = print_statistics.total_weight + filament_weight;
	                append(out_filament_used_g, "%.2lf", filament_weight);
	                if (filament_cost > 0.) {
	                    print_statistics.total_cost = print_statistics.total_cost + filament_cost;
	                    append(out_filament_cost, "%.2lf", filament_cost);
	                }
	            }
	            print_statistics.total_used_filament += used_filament;
	            print_statistics.total_extruded_volume += extruded_volume;
	            print_statistics.total_wipe_tower_filament += has_wipe_tower ? used_filament - extruder.used_filament() : 0.;
	            print_statistics.total_wipe_tower_cost += has_wipe_tower ? (extruded_volume - extruder.extruded_volume())* extruder.filament_density() * 0.001 * extruder.filament_cost() * 0.001 : 0.;
	        }
	        filament_stats_string_out += out_filament_used_mm.first;
            filament_stats_string_out += "\n" + out_filament_used_cm3.first;
            if (out_filament_used_g.second)
                filament_stats_string_out += "\n" + out_filament_used_g.first;
            if (out_filament_cost.second)
               filament_stats_string_out += "\n" + out_filament_cost.first;
            filament_stats_string_out += "\n";
        }
        return filament_stats_string_out;
    }
}

#if 0
// Sort the PrintObjects by their increasing Z, likely useful for avoiding colisions on Deltas during sequential prints.
static inline std::vector<const PrintInstance*> sort_object_instances_by_max_z(const Print &print)
{
    std::vector<const PrintObject*> objects(print.objects().begin(), print.objects().end());
    std::sort(objects.begin(), objects.end(), [](const PrintObject *po1, const PrintObject *po2) { return po1->height() < po2->height(); });
    std::vector<const PrintInstance*> instances;
    instances.reserve(objects.size());
    for (const PrintObject *object : objects)
        for (size_t i = 0; i < object->instances().size(); ++ i)
            instances.emplace_back(&object->instances()[i]);
    return instances;
}
#endif

// Produce a vector of PrintInstances in the order of their ModelInstances in the object and instance lists of print.model().
//BBS: add sort logic for seq-print
std::vector<const PrintInstance*> sort_object_instances_by_model_order(const Print& print, bool init_order)
{
    if (init_order) {
        // Number by position in the model's object and instance lists. Copies of one object can be split
        // into separate PrintObjects, one per distinct transformation, and print.objects() orders those by
        // transformation, so its order is not the list order.
        int order = 0;
        for (const ModelObject *model_object : print.model().objects)
            for (ModelInstance *model_instance : model_object->instances)
                model_instance->arrange_order = ++order;
    }

    // Build up map from ModelInstance* to PrintInstance*
    std::vector<std::pair<const ModelInstance*, const PrintInstance*>> model_instance_to_print_instance;
    model_instance_to_print_instance.reserve(print.num_object_instances());
    for (const PrintObject *print_object : print.objects())
        for (const PrintInstance &print_instance : print_object->instances())
            model_instance_to_print_instance.emplace_back(print_instance.model_instance, &print_instance);
    std::sort(model_instance_to_print_instance.begin(), model_instance_to_print_instance.end(), [](auto &l, auto &r) { return l.first->arrange_order < r.first->arrange_order; });
    if (init_order) {
        // Re-assign the arrange_order so each instance of this print has a unique order number. The
        // numbering above covers the whole model, including the instances of the other plates.
        for (int k = 0; k < model_instance_to_print_instance.size(); k++) {
            const_cast<ModelInstance*>(model_instance_to_print_instance[k].first)->arrange_order = k + 1;
        }
    }

    std::vector<const PrintInstance*> instances;
    instances.reserve(model_instance_to_print_instance.size());
    for (const auto &model_instance_print_instance : model_instance_to_print_instance)
        instances.emplace_back(model_instance_print_instance.second);
    return instances;
}

enum BambuBedType {
    bbtUnknown = 0,
    bbtCoolPlate = 1,
    bbtEngineeringPlate = 2,
    bbtHighTemperaturePlate = 3,
    bbtTexturedPEIPlate         = 4,
    bbtSuperTackPlate = 5,
};

static BambuBedType to_bambu_bed_type(BedType type)
{
    BambuBedType bambu_bed_type = bbtUnknown;
    if (type == btPC)
        bambu_bed_type = bbtCoolPlate;
    else if (type == btEP)
        bambu_bed_type = bbtEngineeringPlate;
    else if (type == btPEI)
        bambu_bed_type = bbtHighTemperaturePlate;
    else if (type == btPTE)
        bambu_bed_type = bbtTexturedPEIPlate;
    else if (type == btPCT)
        bambu_bed_type = bbtCoolPlate;
    else if (type == btSuperTack)
        bambu_bed_type = bbtSuperTackPlate;

    return bambu_bed_type;
}

// Orca IMEX: Returns the PHYSICAL tool indices the active IMEX mode drives, or an EMPTY
// vector in primary mode -- a single tool, so there are no parallel carriages to list.
// The mode's Primary head IS included in parallel modes; callers handle it themselves.
// In copy/mirror parallel modes, secondary carriages never receive tool-change
// commands — the firmware mirrors the primary's moves — so they don't appear in
// tool_ordering.all_extruders(). This helper extracts the active mode's tool string
// from the Print and delegates parsing to IMEXHelpers::parse_imex_active_tools so the
// "phys[:role]" tokenization matches every other IMEX consumer (PartPlate zones,
// GCodeViewer legend, Plater warnings).
// Indices are PHYSICAL T-indices. Callers that need a filament-slot (for PA / temp
// lookups) must resolve via first_filament_for_physical_head or resolve_filament_for_head.
static std::vector<int> get_imex_active_tools(const Print& print)
{
    std::vector<int> active_tools;

    if (!print.config().is_imex.value || print.objects().empty())
        return active_tools;

    const std::string& raw_mode = print.objects().front()->config().imex_parallel_mode.value;
    const std::string  active_mode = raw_mode.empty() ? kImexPrimaryMode : raw_mode;

    // Primary mode drives a single tool, so there are no parallel carriages to list.
    if (active_mode == kImexPrimaryMode)
        return active_tools;

    // An unresolved mode, and a mode the tools array is too short to cover, both hand back an
    // empty tools string, which parses to no tools.
    for (const auto& [phys, role] : parse_imex_active_tools(find_imex_mode(print.config(), active_mode).active_tools))
        active_tools.push_back(phys);
    return active_tools;
}

void GCode::_do_export(Print& print, GCodeOutputStream &file, ThumbnailsGeneratorCallback thumbnail_cb)
{
    PROFILE_FUNC();

    m_print = &print;
    m_multi_diameter_first_band_z = 0.;
    m_nozzle_temp_transition_done.clear();
    m_multi_diameter_filament_first_band_z.assign(print.uses_multiple_nozzle_diameters() ? print.config().filament_diameter.size() : 0, 0.);
    if (print.uses_multiple_nozzle_diameters())
        for (const PrintObject *object : print.objects()) {
            if (object->layers().empty() || std::abs(object->layers().front()->bottom_z()) > EPSILON)
                continue;
            for (const Layer *layer : object->layers())
                for (const LayerRegion *region : layer->regions())
                    if (std::any_of(region->adaptive_merge_patches.begin(), region->adaptive_merge_patches.end(),
                                    [](const AdaptiveMergePatch &patch) { return patch.group_top && patch.bottom_idx == 0 && ! patch.area().empty(); }))
                        m_multi_diameter_first_band_z = std::max(m_multi_diameter_first_band_z, layer->print_z);
            // The bed-contact bands of each filament: its walls, and the fills that reach down to the bed.
            auto touches_bed = [this](int filament_1based, double print_z) {
                const size_t filament = filament_1based > 0 ? size_t(filament_1based - 1) : 0;
                if (filament < m_multi_diameter_filament_first_band_z.size())
                    m_multi_diameter_filament_first_band_z[filament] = std::max(m_multi_diameter_filament_first_band_z[filament], print_z);
            };
            for (const Layer *layer : object->layers())
                for (const LayerRegion *region : layer->regions()) {
                    const PrintRegionConfig &config = region->region().config();
                    if (std::any_of(region->adaptive_merge_patches.begin(), region->adaptive_merge_patches.end(),
                                    [](const AdaptiveMergePatch &patch) { return patch.group_top && patch.bottom_idx == 0; })) {
                        touches_bed(config.outer_wall_filament_id.value, layer->print_z);
                        touches_bed(config.inner_wall_filament_id.value, layer->print_z);
                    }
                    for (const Surface &surface : region->fill_surfaces.surfaces) {
                        const double height = surface.thickness == -1 ? layer->height : surface.thickness;
                        if (layer->print_z - height > EPSILON)
                            continue;
                        const FlowRole role = surface.is_top() ? frTopSolidInfill : (surface.is_solid() ? frSolidInfill : frInfill);
                        touches_bed(int(region->region().extruder(role)), layer->print_z);
                    }
                }
        }
    m_timelapse_pos_picker.init(&print,m_writer.get_xy_offset().cast<coord_t>());
    {
        // Runs the costly per-layer snapshot picker only for a template that names its results.
        const std::string &templ      = print.config().time_lapse_gcode.value;
        m_timelapse_uses_pos          = templ.find("timelapse_pos") != std::string::npos ||
                                        templ.find("has_timelapse_safe_pos") != std::string::npos;
        m_timelapse_uses_clear_to_x0  = templ.find("clear_to_x0") != std::string::npos;
    }
    // init as filament map
    update_layer_related_config(0);

    DoExport::init_gcode_processor(print.config(), m_processor, print.get_layered_nozzle_group_result());
    set_mass_locator(m_processor, print);
    const bool is_bbl_printers = print.is_BBL_printer();
    const bool skip_config_block = print.config().gcode_skip_config_block;
    const PurgeTower &tower = print.purge_tower();
    m_calib_config.clear();
    // Orca: Calibration overrides are reapplied after object/region settings in _extrude().
    // Keep inward wiping from masking retraction and pressure advance artifacts.
    switch (print.calib_mode()) {
    case CalibMode::Calib_PA_Line:
    case CalibMode::Calib_PA_Pattern:
    case CalibMode::Calib_PA_Tower:
    case CalibMode::Calib_Auto_PA_Line:
    case CalibMode::Calib_Retraction_tower:
        m_calib_config.set_key_value("wipe_inward", new ConfigOptionBool(false));
        m_calib_config.set_key_value("retract_after_outer_wall", new ConfigOptionBool(false));
        break;
    default:
        break;
    }
    // resets analyzer's tracking data
    m_last_height  = 0.f;
    m_last_layer_z = 0.f;
    m_max_layer_z  = 0.f;
    m_last_width = 0.f;
    m_last_overhang_percentage = 0.f;
    // Orca: Each export must establish its own reference-plane spacing, including zero on the first layer.
    m_last_overhang_z_distance = -1.0f;
    m_last_layer_accumulated_mass = 0.0;
    m_is_role_based_fan_on.fill(false);
    m_role_based_fan_marker_layer.fill(-1);

    m_fan_mover.reset();
    m_ordering_cache.clear();

    // Belt printer: initialize belt-specific writer via virtual hook.
    this->init_belt_writer(print);
    m_writer.set_is_bbl_machine(is_bbl_printers);

    // G-code axis remap. Only belt printers get one (see
    // BeltTransformPipeline::axis_remap_enabled): a remap left in a profile must
    // not change a non-belt print. Sync the writer's remap state to the current
    // export UNCONDITIONALLY — even at the identity mapping (0,1,2) — so a reused
    // writer never retains a stale non-identity mapping from a prior export.
    // has_axis_remap() returns false at identity, so identity/default output stays
    // unchanged.
    {
        const bool remap = BeltTransformPipeline::axis_remap_enabled(print.config());
        int rx = remap ? int(print.config().gcode_remap_x.value) : int(RemapAxis::PosX);
        int ry = remap ? int(print.config().gcode_remap_y.value) : int(RemapAxis::PosY);
        int rz = remap ? int(print.config().gcode_remap_z.value) : int(RemapAxis::PosZ);
        m_writer.set_axis_remap(rx, ry, rz);
        BoundingBoxf bbox_bed(print.config().printable_area.values);
        m_writer.set_build_volume_max(Vec3d(bbox_bed.max.x(), bbox_bed.max.y(),
                                              print.config().printable_height.value));
    }

    // Belt writers only: travel-speed selection becomes per-point (see
    // GCodeWriter::uses_pointwise_travel_speed()), which must not change for
    // non-belt printers. The writer gets the same test the extrusions use, so a
    // travel is judged against the belt surface (belt_height_above_floor) exactly
    // like the path it leads to. Writer points carry the G-code origin and
    // extruder offset that point_to_gcode() added; the belt surface is described
    // in the object's own frame.
    if (print.config().belt_printer.value) {
        m_writer.set_first_layer_point_test([this](const Vec3d &point_logical) {
            const Vec2d extruder_offset = m_writer.filament() != nullptr ? EXTRUDER_CONFIG(extruder_offset) : Vec2d::Zero();
            // Undo what point_to_gcode() added (m_origin, minus the extruder offset) and
            // what the writer then took off (its XY offset, the plate origin).
            const Vec2d plate_offset = m_writer.get_xy_offset().cast<double>();
            // Judged like the path the travel leads to (see belt_path_height()).
            if (m_belt_travel_target != nullptr && m_belt_travel_target->role() == erBrim)
                return true;
            return this->on_first_layer(Vec3d(point_logical.x() - (m_origin.x() - plate_offset.x()) + extruder_offset.x(),
                                              point_logical.y() - (m_origin.y() - plate_offset.y()) + extruder_offset.y(),
                                              point_logical.z()),
                                        m_belt_travel_target != nullptr ? m_belt_travel_target->width : 0.);
        });
    }

    // How many times will be change_layer() called?
    // change_layer() in turn increments the progress bar status.
    m_layer_count = 0;
    // On a belt, collect_layers_to_print() drops the layers that print nothing (an
    // object's empty lead-in), so they must not be counted here either or the layer
    // count in the file disagrees with its layer changes.
    const bool belt = print.config().belt_printer.value;
    // Counts the print_z that process_layer() prints. It skips a layer whose tool ordering has no extruder, such as
    // the tip of a cone too thin for a wall.
    const auto count_printed_layers = [belt](const auto &objects, const ToolOrdering &tool_ordering) {
        std::vector<coordf_t> zs;
        for (const PrintObject *object : objects) {
            zs.reserve(zs.size() + object->layers().size() + object->support_layers().size());
            for (auto layer : object->layers())
                if (! belt || belt_object_layer_prints_something(*object, *layer))
                    zs.push_back(layer->print_z);
            for (auto layer : object->support_layers())
                if (! belt || layer->has_extrusions())
                    zs.push_back(layer->print_z);
            // Belt brim apron bands each get their own change_layer() call.
            for (const BeltBrimBand &band : object->belt_brim_prologue())
                zs.push_back(band.print_z);
        }
        if (! belt)
            zs.erase(std::remove_if(zs.begin(), zs.end(), [&tool_ordering](coordf_t z) {
                         if (tool_ordering.empty())
                             return true;
                         // The lookup only asserts that z is in the tool ordering. A layer that is not is counted.
                         if (z > (tool_ordering.end() - 1)->print_z + EPSILON)
                             return false;
                         const LayerTools &layer_tools = tool_ordering.tools_for_layer(z);
                         return std::abs(layer_tools.print_z - z) < EPSILON && layer_tools.extruders.empty();
                     }),
                     zs.end());
        if (zs.empty())
            return 0u;
        std::sort(zs.begin(), zs.end());
        //BBS: merge numerically very close Z values.
        auto end_it = std::unique(zs.begin(), zs.end());
        unsigned int layer_count = (unsigned int)(end_it - zs.begin());
        for (auto it = zs.begin(); it != end_it - 1; it++) {
            if (abs(*it - *(it + 1)) < EPSILON)
                layer_count--;
        }
        return layer_count;
    };
    print.throw_if_canceled();

    m_enable_cooling_markers = true;
    this->apply_print_config(print.config());
    m_config.apply(print.default_object_config());
    m_config.apply(print.default_region_config());

    //m_volumetric_speed = DoExport::autospeed_volumetric_limit(print);
    print.throw_if_canceled();

    if (print.has_spiral_mode())
        m_spiral_vase = make_unique<SpiralVase>(print.config());

    if (print.config().max_volumetric_extrusion_rate_slope.value > 0){
        m_pressure_equalizer = make_unique<PressureEqualizer>(print.config(), print.config().gcode_overhangs.value, m_writer.is_bbl_printers());
    		m_enable_extrusion_role_markers = (bool)m_pressure_equalizer;
    } else
	    m_enable_extrusion_role_markers = false;

    if (m_config.small_area_infill_flow_compensation.value && !m_config.small_area_infill_flow_compensation_model.empty())
        m_small_area_infill_flow_compensator = make_unique<SmallAreaInfillFlowCompensator>(print.config());
    
    // Prepare the helper object for replacing placeholders in custom G-code and output filename.
    m_placeholder_parser_integration.parser = print.placeholder_parser();
    m_placeholder_parser_integration.parser.update_timestamp();
    m_placeholder_parser_integration.parser.update_user_name();
    // ORCA_SOURCE_DATE_EPOCH also fixes the numbers random() draws, so that an export can be repeated.
    if (const std::optional<std::time_t> fixed_time = source_date_epoch())
        m_placeholder_parser_integration.context.rng = std::mt19937(static_cast<std::mt19937::result_type>(*fixed_time));
    else
        m_placeholder_parser_integration.context.rng = std::mt19937(std::chrono::high_resolution_clock::now().time_since_epoch().count());
    // Enable passing global variables between PlaceholderParser invocations.
    m_placeholder_parser_integration.context.global_config = std::make_unique<DynamicConfig>();
    print.update_object_placeholders(m_placeholder_parser_integration.parser.config_writable(), ".gcode");
    // A multi-diameter plate printing with a single diameter lays its first layer at that nozzle's height, the same on
    // every object. Custom G-code tells the first layer apart by comparing layer_z against initial_layer_print_height.
    if (print.single_diameter_layering_nozzle() > EPSILON)
        m_placeholder_parser_integration.parser.set("initial_layer_print_height", new ConfigOptionFloat(print.skirt_first_layer_height()));

    // Get optimal tool ordering to minimize tool switches of a multi-exruder print.
    // For a print by objects, find the 1st printing object.
    ToolOrdering tool_ordering;
    unsigned int initial_extruder_id = (unsigned int)-1;
    //BBS: first non-support filament extruder
    unsigned int initial_non_support_extruder_id = (unsigned int) -1;
    unsigned int final_extruder_id   = (unsigned int)-1;
    bool         has_wipe_tower      = false;
    print.m_statistics_by_extruder_count.clear();
    std::vector<int>                                    first_filaments;
    std::vector<int>                                    first_non_support_filaments;
    std::vector<const PrintInstance*> 					print_object_instances_ordering;
    std::vector<const PrintInstance*>::const_iterator 	print_object_instance_sequential_active;
    std::vector<const PrintInstance *>::const_iterator  first_has_extrude_print_object;
    //resize
    first_non_support_filaments.resize(print.config().nozzle_diameter.size(), -1);
    first_filaments.resize(print.config().nozzle_diameter.size(), -1);
    float max_additional_fan = 0.f;
    // Sequential selector prints consume the per-object plans cached by Print::process — they were
    // planned with cross-object nozzle-status threading and match the published stitched result; a
    // fresh construction here would re-plan from a different seed. Static sequential prints keep
    // the fresh per-object construction (byte-identical output).
    const auto &seq_dynamic_orderings   = print.sequential_dynamic_orderings();
    const bool  use_seq_dynamic_cache   = print.is_dynamic_group_reorder() && !seq_dynamic_orderings.empty();
    if (print.config().print_sequence == PrintSequence::ByObject) {
        // Order object instances for sequential print.
        print_object_instances_ordering = sort_object_instances_by_model_order(print);
//        print_object_instances_ordering = sort_object_instances_by_max_z(print);
        // Find the 1st printing object, find its tool ordering and the initial extruder ID.
        print_object_instance_sequential_active = print_object_instances_ordering.begin();
        first_has_extrude_print_object          = print_object_instance_sequential_active;
        bool find_fist_non_support_filament = false;
        for (; print_object_instance_sequential_active != print_object_instances_ordering.end(); ++ print_object_instance_sequential_active) {
            auto cached_ordering = use_seq_dynamic_cache ? seq_dynamic_orderings.find((*print_object_instance_sequential_active)->print_object) : seq_dynamic_orderings.end();
            if (cached_ordering != seq_dynamic_orderings.end()) {
                tool_ordering = cached_ordering->second;
            } else {
                tool_ordering = ToolOrdering(*(*print_object_instance_sequential_active)->print_object, initial_extruder_id);
                tool_ordering.sort_and_build_data(*(*print_object_instance_sequential_active)->print_object,initial_extruder_id);
            }
            // Each instance prints the object's layers separately.
            m_layer_count += count_printed_layers(std::vector<const PrintObject *>{(*print_object_instance_sequential_active)->print_object}, tool_ordering);
            float temp_max_additional_fan = tool_ordering.cal_max_additional_fan(print.config());
            if(temp_max_additional_fan > max_additional_fan )
                        max_additional_fan = temp_max_additional_fan;
            if (!find_fist_non_support_filament && tool_ordering.first_extruder() != (unsigned int) -1) {
                //BBS: try to find the non-support filament extruder if is multi color and initial_extruder is support filament
                if (initial_extruder_id == (unsigned int) -1) {
                    initial_extruder_id = tool_ordering.first_extruder();
                    first_has_extrude_print_object = print_object_instance_sequential_active;
                }

                find_fist_non_support_filament = tool_ordering.cal_non_support_filaments(print.config(), initial_non_support_extruder_id, first_non_support_filaments, first_filaments);
            }
        }
        if (initial_extruder_id == static_cast<unsigned int>(-1))
            // No object to print was found, cancel the G-code export.
            throw Slic3r::SlicingError(_(L("No object can be printed. It may be too small.")));
        // We don't allow switching of extruders per layer by Model::custom_gcode_per_print_z in sequential mode.
        // Use the extruder IDs collected from Regions.
        this->set_extruders(print.extruders());

        has_wipe_tower = print.has_wipe_tower() && tool_ordering.has_wipe_tower();
    } else {
        // Find tool ordering for all the objects at once, and the initial extruder ID.
        // If the tool ordering has been pre-calculated by Print class for wipe tower already, reuse it.
        tool_ordering = print.tool_ordering();
        tool_ordering.assign_custom_gcodes(print);
        // All objects with the same print_z print together.
        m_layer_count = count_printed_layers(print.objects(), tool_ordering);
        float temp_max_additional_fan = tool_ordering.cal_max_additional_fan(print.config());
        if(temp_max_additional_fan > max_additional_fan )
                        max_additional_fan = temp_max_additional_fan;
        if (tool_ordering.all_extruders().empty())
            // No object to print was found, cancel the G-code export.
            throw Slic3r::SlicingError(_(L("No object can be printed. It may be too small.")));
        has_wipe_tower = print.has_wipe_tower() && tool_ordering.has_wipe_tower();
        // Orca: support all extruder priming
        initial_extruder_id = (tower.primes_every_extruder() && has_wipe_tower && !tower.primes_at_print_start(print.config())) ?
            // The priming towers will be skipped.
            tool_ordering.all_extruders().back() :
            // Don't skip the priming towers.
            tool_ordering.first_extruder();

        //BBS: try to find the non-support filament extruder if is multi color and initial_extruder is support filament
        if (initial_extruder_id != static_cast<unsigned int>(-1)) {
            // BBS: try to find the non-support filament extruder if is multi color and initial_extruder is support filament
            // check if has non support filaments
            tool_ordering.cal_non_support_filaments(print.config(), initial_non_support_extruder_id, first_non_support_filaments, first_filaments);
        }

        // In non-sequential print, the printing extruders may have been modified by the extruder switches stored in Model::custom_gcode_per_print_z.
        // Therefore initialize the printing extruders from there.
        this->set_extruders(tool_ordering.all_extruders());
        print_object_instances_ordering =
            // By default, order object instances using nearest-neighbor chaining plus
            // 2-opt and crossing-removal post-processing.
            (print.config().print_order == PrintOrder::Default ? chain_print_object_instances(print)
            // Snake: serpentine row traversal + 2-opt
            : (print.config().print_order == PrintOrder::Snake ? chain_print_object_instances_snake(print)
            // Best of all: run every strategy, pick the shortest total path
            : (print.config().print_order == PrintOrder::BestOfStrategies ? chain_print_object_instances_best_of(print)
            // Otherwise same order as the object list
            : sort_object_instances_by_model_order(print))));




    }
    if (initial_extruder_id == (unsigned int)-1) {
        // Nothing to print!
        initial_extruder_id = 0;
        initial_non_support_extruder_id = 0;
    }

    //could not find non support filmanet, use fisrt print filament
    if (initial_non_support_extruder_id == (unsigned int) -1)
        initial_non_support_extruder_id = initial_extruder_id;

    print.throw_if_canceled();

    // Taken before the object loop, which reassigns initial_extruder_id when printing by object.
    const int compat_first_layer_bed_temp = m_config.bed_temperature_formula == BedTempFormula::btfHighestTemp ?
                                                get_highest_bed_temperature(true, print) :
                                                get_bed_temperature(initial_extruder_id, true, print.config().curr_bed_type);
    const int compat_first_layer_nozzle_temp =
        print.config().nozzle_temperature_initial_layer.get_at(get_filament_config_index((int) initial_extruder_id));

    int extruder_id = get_extruder_id(initial_extruder_id);

    m_cooling_buffer = make_unique<CoolingBuffer>(*this);
    m_cooling_buffer->set_current_extruder(initial_extruder_id, extruder_id);

    // Orca: Initialise AdaptivePA processor filter
    m_pa_processor = std::make_unique<AdaptivePAProcessor>(*this);

    // Update output variables after the extruders were initialized.
    m_placeholder_parser_integration.init(m_writer);

    // Let the start-up script prime the 1st printing tool.

    auto match_physical_extruder_for_each_filament = [](std::vector<int> &filaments, const FullPrintConfig &config) {
        // match the filament to the physical extruder
        std::vector<int> physicial_first_filaments;
        physicial_first_filaments.resize(filaments.size());
        for (int extruder_id = 0; extruder_id < filaments.size(); extruder_id++) {
            // The map value is a firmware tool number, so it may legitimately fall outside this table.
            const int physical_id = config.physical_extruder_map.get_at(extruder_id);
            if (physical_id >= 0 && physical_id < static_cast<int>(physicial_first_filaments.size()))
                physicial_first_filaments[physical_id] = filaments[extruder_id];
        }
        filaments = physicial_first_filaments;
    };
    match_physical_extruder_for_each_filament(first_filaments, m_config);
    this->placeholder_parser().set("first_tools", new ConfigOptionInts(first_filaments));
    this->placeholder_parser().set("first_filaments", new ConfigOptionInts(first_filaments));
    this->placeholder_parser().set("initial_tool", initial_extruder_id);
    this->placeholder_parser().set("initial_extruder", initial_extruder_id);
    // Orca: filament types really extruded on this plate, deduplicated, in filament id order.
    // Joined with '_': safe in URLs and on print hosts, and unlike '-' it does not clash with
    // types that already contain a hyphen (PLA-CF, TPU-95A).
    std::string printing_filament_types;
    {
        std::vector<std::string> types;
        for (const Extruder &extruder : m_writer.extruders()) {
            std::string type = m_config.filament_type.get_at(extruder.id());
            if (std::find(types.begin(), types.end(), type) == types.end())
                types.emplace_back(std::move(type));
        }
        printing_filament_types = boost::algorithm::join(types, "_");
    }
    this->placeholder_parser().set("printing_filament_types", printing_filament_types);
    //BBS
    match_physical_extruder_for_each_filament(first_non_support_filaments, m_config);

    // Logical nozzle grouping for this print (null on paths that don't populate it).
    auto group_result = m_print->get_layered_nozzle_group_result();
    std::vector<int> first_non_support_hotends;
    first_non_support_hotends.reserve(first_non_support_filaments.size());
    for (int filament_id : first_non_support_filaments)
        first_non_support_hotends.push_back(filament_id < 0 ? -1 :
            first_hotend_id_for_gcode_placeholder(group_result, is_bbl_printers, filament_id, (int) get_extruder_id(filament_id)));

    this->placeholder_parser().set("first_non_support_tools", new ConfigOptionInts(first_non_support_filaments));
    this->placeholder_parser().set("first_non_support_filaments", new ConfigOptionInts(first_non_support_filaments));
    this->placeholder_parser().set("first_non_support_hotend", new ConfigOptionInts(first_non_support_hotends));
    this->placeholder_parser().set("initial_no_support_tool", initial_non_support_extruder_id);
    this->placeholder_parser().set("initial_no_support_extruder", initial_non_support_extruder_id);
    this->placeholder_parser().set("initial_no_support_hotend",
        first_hotend_id_for_gcode_placeholder(group_result, is_bbl_printers, (int) initial_non_support_extruder_id,
                                              (int) get_extruder_id(initial_non_support_extruder_id)));
    this->placeholder_parser().set("current_extruder", initial_extruder_id);
    this->placeholder_parser().set("current_hotend",
        first_hotend_id_for_gcode_placeholder(group_result, is_bbl_printers, (int) initial_extruder_id, extruder_id));
    this->placeholder_parser().set("current_filament_id", (int) initial_extruder_id);
    this->placeholder_parser().set("current_extruder_id", extruder_id);
    this->placeholder_parser().set("current_nozzle_id",
        first_nozzle_id_for_gcode_placeholder(group_result, (int) initial_extruder_id, extruder_id));
    // Initial filament/nozzle vocabulary
    this->placeholder_parser().set("initial_filament_id", (int) initial_extruder_id);
    this->placeholder_parser().set("initial_no_support_filament_id", (int) initial_non_support_extruder_id);
    this->placeholder_parser().set("initial_nozzle_id", first_nozzle_id_for_gcode_placeholder(group_result, (int) initial_extruder_id, extruder_id));
    // Rack nozzle the first non-support filament starts on (H3C start G-code reads its diameter).
    this->placeholder_parser().set("initial_no_support_nozzle_id",
        first_nozzle_id_for_gcode_placeholder(group_result, (int) initial_non_support_extruder_id,
                                              (int) get_extruder_id(initial_non_support_extruder_id)));
    this->placeholder_parser().set("nozzle_diameter_at_nozzle_id", new ConfigOptionFloats(get_nozzle_diameters_by_nozzle_id(group_result.get())));
    this->placeholder_parser().set("nozzle_volume_types", new ConfigOptionStrings(get_nozzle_volume_types_by_nozzle_id(group_result.get())));
    //Orca: set the key for compatibilty, scalar values for the initial extruder (variant-aware)
    {
        size_t fi = get_filament_config_index(initial_extruder_id);
        this->placeholder_parser().set("retraction_distance_when_cut", m_config.retraction_distances_when_cut.get_at(fi));
        this->placeholder_parser().set("long_retraction_when_cut", m_config.long_retractions_when_cut.get_at(fi));
        this->placeholder_parser().set("retraction_distance_when_ec", m_config.retraction_distances_when_ec.get_at(fi));
        this->placeholder_parser().set("long_retraction_when_ec", m_config.long_retractions_when_ec.get_at(fi));
    }
    this->placeholder_parser().set("temperature", new ConfigOptionInts(print.config().nozzle_temperature));

    // retraction_distances_when_cut (array), flush_volumetric_speeds, flush_temperatures and
    // filament_cooling_before_tower are set by update_placeholder_parser_with_variant_params()
    // with variant-aware remapping.
    this->placeholder_parser().set("long_retractions_when_cut",new ConfigOptionBools(m_config.long_retractions_when_cut));
    this->placeholder_parser().set("retraction_distances_when_ec", new ConfigOptionFloatsNullable(m_config.retraction_distances_when_ec));
    this->placeholder_parser().set("long_retractions_when_ec",new ConfigOptionBoolsNullable(m_config.long_retractions_when_ec));

    // Bambu's catalog ids of the filaments ("filament_ids" holds Orca's), for G-code the printer firmware reads,
    // such as "M1002 set_next_filament_id". Only read where a profile's G-code names it.
    if (const auto *filament_ids = print.full_print_config().option<ConfigOptionStrings>("filament_ids")) {
        std::vector<std::string> bambu_ids;
        bambu_ids.reserve(filament_ids->values.size());
        for (const std::string &id : filament_ids->values)
            bambu_ids.emplace_back(bambu_filament_id(id));
        this->placeholder_parser().set("bambu_filament_ids", new ConfigOptionStrings(std::move(bambu_ids)));
    }

    this->placeholder_parser().set("max_additional_fan", max_additional_fan);
    this->placeholder_parser().set("first_x_layer_fan_speed", new ConfigOptionFloats(m_config.first_x_layer_fan_speed));
    this->placeholder_parser().set("close_additional_fan_first_x_layers", new ConfigOptionInts(m_config.close_additional_fan_first_x_layers));
    this->placeholder_parser().set("additional_fan_full_speed_layer", new ConfigOptionInts(m_config.additional_fan_full_speed_layer));

    //Set variable for total layer count so it can be used in custom gcode.
    this->placeholder_parser().set("total_layer_count", m_layer_count);
    // Useful for sequential prints.
    this->placeholder_parser().set("current_object_idx", 0);
    // For the start / end G-code to do the priming and final filament pull in case there is no wipe tower provided.
    this->placeholder_parser().set("has_wipe_tower", has_wipe_tower);

    // Position where the nozzle waits to heat, just outside the wipe tower. The tower side is chosen
    // from the full-bed midpoint, then X is clamped to the region every extruder can reach (shared printable
    // polygon) = the full printable_area for all current single/dual printers, so existing output is unchanged.
    Vec2f wipe_tower_wait_pos       = Vec2f::Zero();
    bool  wipe_tower_wait_pos_valid = false;
    if (has_wipe_tower) {
        BoundingBoxf bbx = print.wipe_tower_data().bbx;
        bbx.translate(print.get_fake_wipe_tower().pos.cast<double>());
        BoundingBoxf printer_bed_bbx(m_config.printable_area.values);
        if (bbx.center().x() < printer_bed_bbx.center().x())
            wipe_tower_wait_pos = Vec2f(float(bbx.max.x() + 2.f), float(bbx.center().y()));
        else
            wipe_tower_wait_pos = Vec2f(float(bbx.min.x() - 2.f), float(bbx.center().y()));
        auto printer_bbx = unscaled(get_extents(print.get_extruder_shared_printable_polygon()));
        if (wipe_tower_wait_pos.x() < printer_bbx.min[0]) wipe_tower_wait_pos.x() = float(printer_bbx.min[0]);
        if (wipe_tower_wait_pos.x() > printer_bbx.max[0]) wipe_tower_wait_pos.x() = float(printer_bbx.max[0]);
        wipe_tower_wait_pos_valid = true;
    }
    this->placeholder_parser().set("wipe_tower_wait_pos_x", new ConfigOptionFloat(wipe_tower_wait_pos.x()));
    this->placeholder_parser().set("wipe_tower_wait_pos_y", new ConfigOptionFloat(wipe_tower_wait_pos.y()));
    this->placeholder_parser().set("wipe_tower_wait_pos_valid", new ConfigOptionBool(wipe_tower_wait_pos_valid));
    // Bambu Studio's names for the wait position, used by its profiles.
    this->placeholder_parser().set("wipe_tower_center_pos_x", new ConfigOptionFloat(wipe_tower_wait_pos.x()));
    this->placeholder_parser().set("wipe_tower_center_pos_y", new ConfigOptionFloat(wipe_tower_wait_pos.y()));
    this->placeholder_parser().set("wipe_tower_center_pos_valid", new ConfigOptionBool(wipe_tower_wait_pos_valid));
    this->placeholder_parser().set("has_single_extruder_multi_material_priming", tower.primes_at_print_start(print.config()) && has_wipe_tower);
    this->placeholder_parser().set("total_toolchanges", DoExport::resolve_total_toolchanges(print.wipe_tower_data(), print.tool_ordering()));
    this->placeholder_parser().set("num_extruders", int(print.config().nozzle_diameter.values.size()));
    this->placeholder_parser().set("retract_length", new ConfigOptionFloats(print.config().retraction_length));

    //Orca: support max MAXIMUM_EXTRUDER_NUMBER extruders/filaments
    std::vector<unsigned char> is_extruder_used(std::max(size_t(MAXIMUM_EXTRUDER_NUMBER), print.config().filament_diameter.size()), 0);
    for (unsigned int extruder : tool_ordering.all_extruders())
        is_extruder_used[extruder] = true;

    // Orca IMEX: mark the LOGICAL filament slot each active SECONDARY carriage
    // will load during the print.  is_extruder_used is logical-slot indexed
    // (consumed as `is_extruder_used[N]` in machine_start_gcode templates), but
    // get_imex_active_tools returns PHYSICAL extruder indices.  On any printer
    // with physical_extruder_map size > 1 (MMU/AFC), writing the physical index
    // into a logical-indexed array marks the wrong slot.
    //
    // The primary is intentionally SKIPPED here — its filament is already
    // covered by tool_ordering.all_extruders() above (which lists the slots the
    // objects on the plate are actually assigned to).  Marking the primary
    // again via the pem `first_filament_for_physical_head` fallback would
    // pollute is_extruder_used with the *first* slot routed to the primary's
    // physical extruder, which is generally not the slot the user assigned to
    // the printing object.  Same skip-primary pattern as the IMEX PA emission
    // path in _do_export().
    //
    // For secondaries: translate physical -> logical via the per-plate
    // imex_head_filament_map (set by the IMEX ghost picker), with
    // first_filament_for_physical_head as the fallback when no override is set.
    if (print.config().is_imex.value && !print.objects().empty()
        && initial_extruder_id != (unsigned int)-1) {
        const auto plate_head_map = parse_imex_head_filament_map(
            print.objects().front()->config().imex_head_filament_map.value);
        const ConfigOptionInts& pem = print.config().physical_extruder_map;
        // Bounds-checked, not get_at(): a clamp would suppress whichever head sits at pem[0].
        // A miss stays -1 and matches no head, so nothing is skipped -- see IMEXHelpers.hpp.
        const int primary_physical =
            ((int) initial_extruder_id >= 0 &&
             (int) initial_extruder_id < (int) pem.values.size())
                ? pem.values[(int) initial_extruder_id]
                : -1;
        // Bound by the array, not by the filament count. The array is padded to
        // MAXIMUM_EXTRUDER_NUMBER on purpose: start G-code addresses HEADS through it
        // (fdm_toolchanger_common.json gates M104 T0..T5 on it), and a parallel copy print has
        // more heads than filaments by definition. PlaceholderParser clamps an out-of-range
        // first_layer_temperature read to filament 0, which is the right temperature when every
        // head is printing the same filament. Narrowing this to the filament count leaves the
        // secondary carriages unheated.
        for (int logical : imex_secondary_logical_slots(
                get_imex_active_tools(print), primary_physical, plate_head_map, pem))
            if (logical >= 0 && logical < (int) is_extruder_used.size())
                is_extruder_used[logical] = true;
    }

    this->placeholder_parser().set("is_extruder_used", new ConfigOptionBools(is_extruder_used));

    {
        BoundingBoxf bbox_bed(print.config().printable_area.values);
        Vec2f plate_offset = m_writer.get_xy_offset();
        this->placeholder_parser().set("print_bed_min", new ConfigOptionFloats({ bbox_bed.min.x(), bbox_bed.min.y()}));
        this->placeholder_parser().set("print_bed_max", new ConfigOptionFloats({ bbox_bed.max.x(), bbox_bed.max.y()}));
        this->placeholder_parser().set("print_bed_size", new ConfigOptionFloats({ bbox_bed.size().x(), bbox_bed.size().y() }));

        BoundingBoxf bbox;
        auto pts = std::make_unique<ConfigOptionPoints>();
        if (print.calib_mode() == CalibMode::Calib_PA_Pattern) {
            //PA_Pattern can have any size or arrangement - not dependent on 3mf model size
            bbox = bbox_bed;
            bbox.offset(-25.0);
            // add 4 corner points of bbox into pts
            pts->values.reserve(4);
            pts->values.emplace_back(bbox.min.x(), bbox.min.y());
            pts->values.emplace_back(bbox.max.x(), bbox.min.y());
            pts->values.emplace_back(bbox.max.x(), bbox.max.y());
            pts->values.emplace_back(bbox.min.x(), bbox.max.y());

        } else if (print.calib_mode() == CalibMode::Calib_PA_Line) {
            // Derive X bounds from the actual calibration geometry.
            CalibPressureAdvanceLine temp_pa_line_forsize(this);
            BoundingBoxf pattern_extents = temp_pa_line_forsize.print_extents(bbox_bed);

            bbox = bbox_bed;
            bbox.offset(-25.0);
            bbox.min.x() = std::max(pattern_extents.min.x(), bbox.min.x());
            bbox.max.x() = std::min(pattern_extents.max.x(), bbox.max.x());
            
            pts->values.reserve(4);
            pts->values.emplace_back(bbox.min.x(), bbox.min.y());
            pts->values.emplace_back(bbox.max.x(), bbox.min.y());
            pts->values.emplace_back(bbox.max.x(), bbox.max.y());
            pts->values.emplace_back(bbox.min.x(), bbox.max.y());

        } else {
            // Convex hull of the 1st layer extrusions, for bed leveling and placing the initial purge line.
            // It encompasses the object extrusions, support extrusions, skirt, brim, wipe tower.
            // It does NOT encompass user extrusions generated by custom G-code,
            // therefore it does NOT encompass the initial purge line.
            // It does NOT encompass MMU/MMU2 starting (wipe) areas.
            pts->values.reserve(print.first_layer_convex_hull().size());
            for (const Point &pt : print.first_layer_convex_hull().points)
                pts->values.emplace_back(print.translate_to_print_space(pt));
            bbox = BoundingBoxf((pts->values));
        }
        this->placeholder_parser().set("first_layer_print_convex_hull", pts.release());
        this->placeholder_parser().set("first_layer_print_min", new ConfigOptionFloats({bbox.min.x(), bbox.min.y()}));
        this->placeholder_parser().set("first_layer_print_max", new ConfigOptionFloats({bbox.max.x(), bbox.max.y()}));
        this->placeholder_parser().set("first_layer_print_size", new ConfigOptionFloats({ bbox.size().x(), bbox.size().y() }));
        if (bbox.defined)
            m_processor.result().first_layer_print_bbox = bbox;

        {  
            // use first layer convex_hull union with each object's bbox to check whether in head detect zone
            Polygons object_projections;
            for (auto& obj : print.objects()) {
                for (auto& instance : obj->instances()) {
                    const auto& bbox = instance.get_bounding_box();
                    Point min_p{ coord_t(scale_(bbox.min.x())),coord_t(scale_(bbox.min.y())) };
                    Point max_p{ coord_t(scale_(bbox.max.x())),coord_t(scale_(bbox.max.y())) };
                    Polygon instance_projection = {
                        {min_p.x(),min_p.y()},
                        {max_p.x(),min_p.y()},
                        {max_p.x(),max_p.y()},
                        {min_p.x(),max_p.y()}
                    };
                    object_projections.emplace_back(std::move(instance_projection));
                }
            }
            object_projections.emplace_back(print.first_layer_convex_hull());

            Polygons project_polys = union_(object_projections);
            Polygon  head_wrap_detect_zone;
            for (auto& point : print.config().head_wrap_detect_zone.values)
                head_wrap_detect_zone.append(scale_(point).cast<coord_t>() + scale_(plate_offset).cast<coord_t>());

            this->placeholder_parser().set("in_head_wrap_detect_zone", !intersection_pl(project_polys, {head_wrap_detect_zone}).empty());
        }

        {
            coordf_t max_print_z = 0;
            for (auto& obj : print.objects()) {
                max_print_z = std::max(max_print_z, (*std::max_element(obj->layers().begin(), obj->layers().end(), [](Layer* a, Layer* b) { return a->print_z < b->print_z; }))->print_z);
            }
            this->placeholder_parser().set("max_print_z", new ConfigOptionInt(std::ceil(max_print_z)));
        }

        BoundingBoxf mesh_bbox(m_config.bed_mesh_min, m_config.bed_mesh_max);
        auto         mesh_margin = m_config.adaptive_bed_mesh_margin.value;
        mesh_bbox.min            = mesh_bbox.min.cwiseMax((bbox.min.array() - mesh_margin).matrix());
        mesh_bbox.max            = mesh_bbox.max.cwiseMin((bbox.max.array() + mesh_margin).matrix());
        this->placeholder_parser().set("adaptive_bed_mesh_min", new ConfigOptionFloats({mesh_bbox.min.x(), mesh_bbox.min.y()}));
        this->placeholder_parser().set("adaptive_bed_mesh_max", new ConfigOptionFloats({mesh_bbox.max.x(), mesh_bbox.max.y()}));

        auto probe_dist_x  = std::max(1., m_config.bed_mesh_probe_distance.value.x());
        auto probe_dist_y  = std::max(1., m_config.bed_mesh_probe_distance.value.y());
        int  probe_count_x = std::max(3, (int) std::ceil(mesh_bbox.size().x() / probe_dist_x) + 1);
        int  probe_count_y = std::max(3, (int) std::ceil(mesh_bbox.size().y() / probe_dist_y) + 1);
        auto bed_mesh_algo = "bicubic";
        if (probe_count_x * probe_count_y <= 6) { // lagrange needs up to a total of 6 mesh points
            bed_mesh_algo = "lagrange";
        }
        else
            if(print.config().gcode_flavor == gcfKlipper){
              // bicubic needs 4 probe points per axis
              probe_count_x = std::max(probe_count_x,4);
              probe_count_y = std::max(probe_count_y,4);
            }
        this->placeholder_parser().set("bed_mesh_probe_count", new ConfigOptionInts({probe_count_x, probe_count_y}));
        this->placeholder_parser().set("bed_mesh_algo", bed_mesh_algo);
        // get center without wipe tower
        BoundingBoxf bbox_wo_wt; // bounding box without wipe tower
        for (auto &objPtr : print.objects()) {
            BBoxData data;
            bbox_wo_wt.merge(unscaled(objPtr->get_first_layer_bbox(data.area, data.layer_height, data.name)));
        }
        auto center = bbox_wo_wt.center();
        this->placeholder_parser().set("first_layer_center_no_wipe_tower", new ConfigOptionFloats{ {center.x(),center.y()}});
    }
    // Orca: the filament's "activate_chamber_temp_control" only takes effect when the printer supports chamber
    // temperature control. The filament option is hidden when the printer option is off, but keeps its stored value.
    bool activate_chamber_temp_control = false;
    auto max_chamber_temp              = 0;
    for (const auto &extruder : m_writer.extruders()) {
        activate_chamber_temp_control |= m_config.activate_chamber_temp_control.get_at(extruder.id());
        max_chamber_temp = std::max(max_chamber_temp, m_config.chamber_temperature.get_at(extruder.id()));
    }
    activate_chamber_temp_control &= m_config.support_chamber_temp_control.value;
    {
        BedType curr_bed_type = m_config.curr_bed_type;

        int min_temperature_vitrification = std::numeric_limits<int>::max();
        for (const auto& extruder : m_writer.extruders())
            min_temperature_vitrification = std::min(min_temperature_vitrification, m_config.temperature_vitrification.get_at(extruder.id()));


        std::string first_layer_bed_temp_str;
        const ConfigOptionInts* first_bed_temp_opt = m_config.option<ConfigOptionInts>(get_bed_temp_1st_layer_key((BedType)curr_bed_type));
        const ConfigOptionInts* bed_temp_opt = m_config.option<ConfigOptionInts>(get_bed_temp_key((BedType)curr_bed_type));
        int target_bed_temp = 0;
        if (m_config.bed_temperature_formula == BedTempFormula::btfHighestTemp)
            target_bed_temp = get_highest_bed_temperature(true, print);
        else
            target_bed_temp = get_bed_temperature(initial_extruder_id, true, curr_bed_type);

        this->placeholder_parser().set("bbl_bed_temperature_gcode", new ConfigOptionBool(false));
        this->placeholder_parser().set("bed_temperature_initial_layer", new ConfigOptionInts(*first_bed_temp_opt));
        this->placeholder_parser().set("bed_temperature", new ConfigOptionInts(*bed_temp_opt));
        this->placeholder_parser().set("bed_temperature_initial_layer_single", new ConfigOptionInt(target_bed_temp));
        this->placeholder_parser().set("bed_temperature_initial_layer_vector", new ConfigOptionString());
        this->placeholder_parser().set("chamber_temperature", new ConfigOptionInts(m_config.chamber_temperature));
        this->placeholder_parser().set("overall_chamber_temperature", new ConfigOptionInt(max_chamber_temp));
        this->placeholder_parser().set("chamber_minimal_temperature", new ConfigOptionInts(m_config.chamber_minimal_temperature));
        this->placeholder_parser().set("enable_high_low_temp_mix", new ConfigOptionBool(!print.need_check_multi_filaments_compatibility()));
        this->placeholder_parser().set("min_vitrification_temperature", new ConfigOptionInt(min_temperature_vitrification));

        // SoftFever: support variables `first_layer_temperature` and `first_layer_bed_temperature`
        this->placeholder_parser().set("first_layer_bed_temperature", new ConfigOptionInts(*first_bed_temp_opt));
        this->placeholder_parser().set("first_layer_temperature", new ConfigOptionInts(m_config.nozzle_temperature_initial_layer));
        this->placeholder_parser().set("max_print_height",new ConfigOptionInt(m_config.printable_height));
        this->placeholder_parser().set("z_offset", new ConfigOptionFloat(m_config.z_offset));
        this->placeholder_parser().set("model_name", new ConfigOptionString(print.get_model_name()));
        this->placeholder_parser().set("plate_number", new ConfigOptionString(print.get_plate_number_formatted()));
        this->placeholder_parser().set("plate_name", new ConfigOptionString(print.get_plate_name()));
        this->placeholder_parser().set("first_layer_height", new ConfigOptionFloat(m_config.initial_layer_print_height.value));

        auto used_filaments = print.get_slice_used_filaments(false);
        this->placeholder_parser().set("is_all_bbl_filament", std::all_of(used_filaments.begin(), used_filaments.end(), [&](auto idx) {
            return m_config.filament_vendor.get_at(idx) == "Bambu Lab";
            }));

        //add during_print_exhaust_fan_speed
        std::vector<int> during_print_exhaust_fan_speed_num;
        during_print_exhaust_fan_speed_num.reserve(m_config.during_print_exhaust_fan_speed.size());
        for (const auto& item : m_config.during_print_exhaust_fan_speed.values)
            during_print_exhaust_fan_speed_num.emplace_back((int)(item / 100.0 * 255));
        this->placeholder_parser().set("during_print_exhaust_fan_speed_num", new ConfigOptionInts(during_print_exhaust_fan_speed_num));

        //BBS: calculate the volumetric speed of outer wall. Ignore pre-object setting and multi-filament, and just use the default setting
        float outer_wall_volumetric_speed = get_outer_wall_volumetric_speed(m_config, print, initial_non_support_extruder_id,
                                                                            (int) get_filament_config_index((int) initial_non_support_extruder_id),
                                                                            get_extruder_id(initial_non_support_extruder_id));
        this->placeholder_parser().set("outer_wall_volumetric_speed", new ConfigOptionFloat(outer_wall_volumetric_speed));

        auto first_layer_filaments = print.get_slice_used_filaments(true);
        bool has_tpu_in_first_layer = std::any_of(first_layer_filaments.begin(), first_layer_filaments.end(), [&](unsigned int idx) { return m_config.filament_type.get_at(idx) == "TPU"; });
        this->placeholder_parser().set("has_tpu_in_first_layer", new ConfigOptionBool(has_tpu_in_first_layer));

        if (print.calib_params().mode == CalibMode::Calib_PA_Line) {
            this->placeholder_parser().set("scan_first_layer", new ConfigOptionBool(false));
        }
    }
    {                                                                         // hold chamber temp for flat print: Flag
        double print_area_sum_threshold = 40000.0, pring_hight_threshold = 0.3; // thresholds in mm^2 and mm as units
        // A multi-diameter plate printing with a single diameter lays its first layer at that nozzle's height.
        const double chamber_first_layer_height = print.single_diameter_layering_nozzle() > EPSILON ?
            print.skirt_first_layer_height() : print.config().initial_layer_print_height.value;

        double   area_sum_temp  = 0.0;
        coordf_t max_hight_temp = -1.0;
        for (ObjectID print_object_ID_t : print.print_object_ids()) {
            const PrintObject *print_object = print.get_object(print_object_ID_t);
            // object hight
            if (!print_object->layers().empty() && print_object->layers().back()->print_z > max_hight_temp) max_hight_temp = print_object->layers().back()->print_z;
            // object area
            if (!print_object->layers().empty() && print_object->layers().front()->print_z < chamber_first_layer_height + EPSILON &&
                !print_object->layers().front()->lslices.empty()) {
                ExPolygons temp_Expolys = print_object->layers().front()->lslices;
                for (ExPolygon &temp_Expoly : temp_Expolys) { area_sum_temp += temp_Expoly.area(); }
            }
            // suport area
            if (!print_object->support_layers().empty() && print_object->support_layers().front()->print_z < chamber_first_layer_height + EPSILON &&
                !print_object->support_layers().front()->support_islands.empty()) {
                ExPolygons temp_Expolys = print_object->support_layers().front()->support_islands;
                for (ExPolygon &temp_Expoly : temp_Expolys) { area_sum_temp += temp_Expoly.area(); }
            }
            // brim area
            if (print.m_brimMap.find(print_object_ID_t) != print.m_brimMap.end() && !print.m_brimMap.at(print_object_ID_t).entities.empty()) { // contain brim
                for (const ExtrusionEntity *entities_temp : print.m_brimMap.at(print_object_ID_t).entities) {
                    Polygons temp_Expolys;
                    entities_temp->polygons_covered_by_spacing(temp_Expolys, 0.0f);
                    for (Polygon &temp_Expoly : temp_Expolys) { area_sum_temp += temp_Expoly.area(); }
                }
            }
        }
        // wipe tower area
        if (has_wipe_tower && print.wipe_tower_data().wipe_tower_mesh_data) {
            Polygon temp_Expoly = print.wipe_tower_data().wipe_tower_mesh_data->bottom;
            area_sum_temp += temp_Expoly.area();
        }
        bool hold_chamber_temp_for_flat_print = max_hight_temp > 0 && max_hight_temp < pring_hight_threshold && area_sum_temp > print_area_sum_threshold * 1.0e10;
        this->placeholder_parser().set("hold_chamber_temp_for_flat_print", new ConfigOptionBool(hold_chamber_temp_for_flat_print));
    }

    this->placeholder_parser().set_deferred("print_time_total_sec", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Print_Time_Total_Sec_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("print_time_day", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Print_Time_Day_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("print_time_hour", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Print_Time_Hour_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("print_time_minute", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Print_Time_Minute_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("print_time_sec", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Print_Time_Sec_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("used_filament_length", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Used_Filament_Length_Placeholder, m_writer.is_bbl_printers()));
    // The final print statistics are known only after the whole G-code is generated, so they are filled in during post-processing too.
    // The running extruded_* totals are left alone; profiles use them as numbers.
    this->placeholder_parser().set_deferred("used_filament", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Used_Filament_Length_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("print_time", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Normal_Print_Time_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("normal_print_time", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Normal_Print_Time_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("silent_print_time", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Silent_Print_Time_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("total_weight", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Total_Weight_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("total_cost", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Total_Cost_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("total_wipe_tower_cost", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Total_Wipe_Tower_Cost_Placeholder, m_writer.is_bbl_printers()));
    this->placeholder_parser().set_deferred("total_wipe_tower_filament", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Total_Wipe_Tower_Filament_Placeholder, m_writer.is_bbl_printers()));

    // Sync variant-mapped params into placeholder_parser before processing start gcode
    update_placeholder_parser_with_variant_params();

    // IDEX/IQEX: set {imex_mode}, {imex_mode_index}, {imex_mode_gcode} placeholders before
    // any G-code script is processed so they are available in machine_start_gcode,
    // filament_start_gcode, filament_end_gcode, change_filament_gcode, etc.
    // {imex_mode_names} and {imex_mode_gcodes} array placeholders are already accessible
    // via the printer config (e.g. {imex_mode_names[0]}, {imex_mode_gcodes[1]}).
    std::string imex_active_mode;
    int         imex_active_mode_index = 0;
    std::string imex_active_mode_gcode;
    m_imex_parallel_mode.clear();
    m_imex_head_filament_map.clear();
    if (print.config().is_imex.value && !print.objects().empty()) {
        const std::string& raw = print.objects().front()->config().imex_parallel_mode.value;
        imex_active_mode = raw.empty() ? kImexPrimaryMode : raw;
        m_imex_head_filament_map = parse_imex_head_filament_map(
            print.objects().front()->config().imex_head_filament_map.value);
        // Look `name` up in the printer's mode table, filling in its index, script and
        // tool roster. False means the name matches no row, i.e. the mode is unresolved.
        // find_imex_mode() owns the "which row, and what if a sibling array is short"
        // rule for every IMEX consumer; see IMEXHelpers.hpp.
        std::string imex_active_mode_tools;
        auto resolve_mode = [&](const std::string& name) {
            const ImexMode mode = find_imex_mode(print.config(), name);
            if (!mode.found())
                return false;
            imex_active_mode_index = mode.index;
            imex_active_mode_gcode = mode.gcode;
            imex_active_mode_tools = mode.active_tools;
            return true;
        };
        // An unresolved mode name falls back to Primary rather than being carried into the
        // parallel-mode paths. `imex_parallel_mode` is a plain string stored on the plate and
        // matched against the printer's `imex_mode_names` by value, so it goes stale whenever
        // the two drift apart -- a mode renamed or deleted after a plate was set to it, or a
        // project shared between printer presets that name their modes differently.
        //
        // Without the fallback the exporter took every "not Primary" branch while every lookup
        // keyed on the mode name came back empty, and wrote a file that is wrong rather than
        // merely unconfigured: the 1st->2nd layer temperature branch is mutually exclusive with
        // the standard one, so an empty active-tool roster meant NO head got its transition and
        // all of them held nozzle_temperature_initial_layer for the whole print; and
        // imex_suppresses_bare_toolchange() dropped the initial T<n> on the assumption that a
        // mode script would select the tool, while the mode script -- also looked up by name --
        // did not exist. Print::validate()'s IMEX rules did not catch it either: they resolve
        // the same name to an empty tools string, which yields no declared primary and skips
        // the guard. Primary is the one interpretation that is always well-formed: single
        // carriage, ordinary temperatures, ordinary tool changes.
        //
        // Warned rather than silent, and warned rather than blocked. Silent is not an option:
        // the plate still labels itself with the stale mode and draws no zones (PartPlate's
        // zone builder returns early on the same unresolved state), so a user who asked for two
        // parts in copy mode would get one with nothing anywhere saying why. Blocking is not an
        // option either -- opening someone else's 3MF on a differently-named preset is a
        // legitimate way to arrive here, and the Primary interpretation prints correctly, so
        // refusing to slice would be a regression for a case that has a good answer.
        //
        // The second trigger below is the ragged-table case, and it lands here rather than
        // anywhere else because the damage is identical: the mode's name resolves, but the
        // printer's `imex_mode_active_tools` is too short to reach its row (or the row is
        // explicitly empty), so the roster every branch above keys on comes back empty and
        // the export takes the parallel path with nothing in it. Nothing used to report
        // that -- half the lookup sites in the tree turned a short tools array into "mode
        // not found" and the other half did not, and this one did not. One rule now, in
        // find_imex_mode(), and one warning, here.
        const bool imex_mode_resolved = resolve_mode(imex_active_mode);
        if (imex_active_mode != kImexPrimaryMode && (!imex_mode_resolved || imex_active_mode_tools.empty())) {
            print.active_step_add_warning(
                PrintStateBase::WarningLevel::NON_CRITICAL,
                imex_mode_resolved
                    ? Slic3r::format(_(L("The IDEX/IQEX mode \"%1%\" has no tools assigned on the selected printer. "
                                         "Printing in Primary mode instead. Assign the mode's tools in Printer "
                                         "Settings, or pick another mode from the plate's IDEX/IQEX button.")),
                                     imex_active_mode)
                    : Slic3r::format(_(L("This plate is set to the IDEX/IQEX mode \"%1%\", which the selected printer "
                                         "does not define. Printing in Primary mode instead. Pick a mode from the "
                                         "plate's IDEX/IQEX button, or restore the mode in Printer Settings.")),
                                     imex_active_mode));
            imex_active_mode       = kImexPrimaryMode;
            imex_active_mode_index = 0;
            imex_active_mode_gcode.clear();
            imex_active_mode_tools.clear();
            // Primary is a real row in the table (always the first one), so it may carry its own
            // setup script; resolve it the same way any other selected mode would be.
            resolve_mode(imex_active_mode);
        }
        m_imex_parallel_mode = imex_active_mode;
    }
    this->placeholder_parser().set("imex_mode",       imex_active_mode);
    this->placeholder_parser().set("imex_mode_index", imex_active_mode_index);
    this->placeholder_parser().set("imex_mode_gcode", imex_active_mode_gcode);

    // IDEX/IQEX: process mode G-code BEFORE machine_start_gcode so that any
    // {global abc = 1} declarations in the mode script are visible to machine_start_gcode.
    // The processed result is buffered here and written to the file after temp setup below.
    std::string imex_processed_gcode;
    if (!imex_active_mode_gcode.empty())
        imex_processed_gcode = this->placeholder_parser_process(
            "imex_mode_gcode", imex_active_mode_gcode, initial_extruder_id);
    // Expand the file header only after the start-up placeholders and writer state are ready.
    // Use the regular custom G-code path so invalid placeholders report the template name.
    if (!print.config().file_start_gcode.value.empty())
        file.writeln(this->placeholder_parser_process("file_start_gcode", print.config().file_start_gcode.value, initial_extruder_id));

    // Orca: Don't output Header block if BTT thumbnail is identified in the list
    // Get the thumbnails value as a string
    std::string thumbnails_value = print.config().option<ConfigOptionString>("thumbnails")->value;
    // search string for the BTT_TFT label
    bool has_BTT_thumbnail = (thumbnails_value.find("BTT_TFT") != std::string::npos);

    if(!has_BTT_thumbnail){
        file.write_format("; HEADER_BLOCK_START\n");
        // Write information on the generator.
        file.write_format("; generated by %s on %s\n", Slic3r::header_slic3r_generated().c_str(), Slic3r::Utils::local_timestamp().c_str());
        if (is_bbl_printers)
            file.write_format(";%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Estimated_Printing_Time_Placeholder, m_writer.is_bbl_printers()).c_str());
        //BBS: total layer number
        file.write_format(";%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Total_Layer_Number_Placeholder, m_writer.is_bbl_printers()).c_str());
        //Orca: extra check for bbl printer
        if (is_bbl_printers) {
            if (print.calib_params().mode == CalibMode::Calib_None) { // Don't support skipping in cali mode
                // list all label_object_id with sorted order here
                m_enable_exclude_object = true;
                m_label_objects_ids.clear();
                m_label_objects_ids.reserve(print.num_object_instances());
                for (const PrintObject *print_object : print.objects())
                    for (const PrintInstance &print_instance : print_object->instances())
                        m_label_objects_ids.push_back(print_instance.model_instance->get_labeled_id());

                std::sort(m_label_objects_ids.begin(), m_label_objects_ids.end());

                std::string objects_id_list = "; model label id: ";
                for (auto it = m_label_objects_ids.begin(); it != m_label_objects_ids.end(); it++)
                    objects_id_list += (std::to_string(*it) + (it != m_label_objects_ids.end() - 1 ? "," : "\n"));
                file.writeln(objects_id_list);
            } else {
                m_enable_exclude_object = false;
                m_label_objects_ids.clear();
            }
    }

    {
        std::string filament_density_list = "; filament_density: ";
        (filament_density_list+=m_config.filament_density.serialize()) +='\n';
        file.writeln(filament_density_list);

        std::string filament_diameter_list = "; filament_diameter: ";
        (filament_diameter_list += m_config.filament_diameter.serialize()) += '\n';
        file.writeln(filament_diameter_list);

        coordf_t max_height_z = -1;
        for (const auto& object : print.objects())
            max_height_z = std::max(object->layers().back()->print_z, max_height_z);

        std::ostringstream max_height_z_tip;
        max_height_z_tip<<"; max_z_height: " << std::fixed << std::setprecision(2) << max_height_z << '\n';
        file.writeln(max_height_z_tip.str());
    }

    {
        auto used_filaments = print.get_slice_used_filaments(false);
        std::ostringstream out;
        out << "; filament: ";
        for (size_t idx = 0; idx < used_filaments.size(); ++idx) {
            if (idx != 0)
                out << ',';
            out << used_filaments[idx] + 1;
        }
        file.writeln(out.str());
    }

    file.write_format("; HEADER_BLOCK_END\n\n");
    }

      // BBS: write global config at the beginning of gcode file because printer
      // need these config information
      // Append full config, delimited by two 'phony' configuration keys
      // CONFIG_BLOCK_START and CONFIG_BLOCK_END. The delimiters are structured
      // as configuration key / value pairs to be parsable by older versions of
      // PrusaSlicer G-code viewer.
    {
        if (is_bbl_printers && !skip_config_block) {
            file.write("; CONFIG_BLOCK_START\n");
            std::string full_config;
            append_full_config(print, full_config);
            if (!full_config.empty())
                file.write(full_config);

            // SoftFever: write compatiple image
            file.write_format("; first_layer_bed_temperature = %d\n", compat_first_layer_bed_temp);
            file.write_format("; first_layer_temperature = %d\n", compat_first_layer_nozzle_temp);
            file.write("; CONFIG_BLOCK_END\n\n");
        } else if (thumbnail_cb != nullptr) {
            // generate the thumbnails
            auto [thumbnails, errors] = GCodeThumbnails::make_and_check_thumbnail_list(print.full_print_config());

            if (errors != enum_bitmask<ThumbnailError>()) {
                std::string error_str = _(L("Invalid thumbnails value:"));
                error_str += GCodeThumbnails::get_error_string(errors);
                throw Slic3r::ExportError(error_str);
            }

            if (!thumbnails.empty())
                GCodeThumbnails::export_thumbnails_to_file(
                    thumbnail_cb, print.get_plate_index(), thumbnails, [&file](const char* sz) { file.write(sz); }, [&print]() { print.throw_if_canceled(); });
        }
    }

    // Belt printer: the tilt and transform settings the G-code viewer reads back. They
    // are comments outside the config block, so they go after the thumbnails that a
    // BTT TFT firmware needs first, and are written whether or not that header block is.
    this->write_belt_header(file, print);

    // Write some terse information on the slicing parameters.
    const PrintObject *first_object         = print.objects().front();
    const double       layer_height         = first_object->config().layer_height.value;
    const double       initial_layer_print_height   = print.config().initial_layer_print_height.value;
    for (size_t region_id = 0; region_id < print.num_print_regions(); ++ region_id) {
        const PrintRegion &region = print.get_print_region(region_id);
        file.write_format("; external perimeters extrusion width = %.2fmm\n", region.flow(*first_object, frExternalPerimeter, layer_height).width());
        file.write_format("; perimeters extrusion width = %.2fmm\n",          region.flow(*first_object, frPerimeter,         layer_height).width());
        file.write_format("; infill extrusion width = %.2fmm\n",              region.flow(*first_object, frInfill,            layer_height).width());
        file.write_format("; solid infill extrusion width = %.2fmm\n",        region.flow(*first_object, frSolidInfill,       layer_height).width());
        file.write_format("; top infill extrusion width = %.2fmm\n",          region.flow(*first_object, frTopSolidInfill,    layer_height).width());
        if (print.has_support_material())
            file.write_format("; support material extrusion width = %.2fmm\n", support_material_flow(first_object).width());
        if (print.config().initial_layer_line_width.value > 0)
            file.write_format("; first layer extrusion width = %.2fmm\n",   region.flow(*first_object, frPerimeter, initial_layer_print_height, true).width());
        file.write_format("\n");
    }

    file.write_format("; EXECUTABLE_BLOCK_START\n");

    // Set for every printer, as the object label comments use these ids too.
    assign_object_label_ids(print);
    // SoftFever
    if( m_enable_exclude_object)
        file.write(set_object_info(&print));

    // adds tags for time estimators
    file.write_format(";%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::First_Line_M73_Placeholder, m_writer.is_bbl_printers()).c_str());

    // Emit machine envelope limits for the Marlin firmware.
    this->print_machine_envelope(file, print);

    // Disable fan.
    if (m_config.auxiliary_fan.value && print.config().close_fan_the_first_x_layers.get_at(initial_extruder_id)) {
        file.write(m_writer.set_fan(0));
        //BBS: disable additional fan
        file.write(m_writer.set_additional_fan(0, m_config.sync_auxiliary_fan_to_second_fan.value));
    }

    std::string machine_start_gcode = this->placeholder_parser_process("machine_start_gcode", print.config().machine_start_gcode.value, initial_extruder_id);
    if (print.config().gcode_flavor != gcfKlipper) {
        // Set bed temperature if the start G-code does not contain any bed temp control G-codes.
        this->_print_first_layer_bed_temperature(file, print, machine_start_gcode, initial_extruder_id, true);
        // Set extruder(s) temperature before and after start G-code.
        this->_print_first_layer_extruder_temperatures(file, print, machine_start_gcode, initial_extruder_id, false);
    }

    // adds tag for processor
    file.write_format(";%s%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, m_writer.is_bbl_printers()).c_str(), ExtrusionEntity::role_to_string(erCustom).c_str());

    // Orca: set chamber temperature at the beginning of gcode file
    if (activate_chamber_temp_control && max_chamber_temp > 0){
        int temp_out =0;
        if(!custom_gcode_sets_temperature(machine_start_gcode,141,191,false,temp_out))
            file.write(m_writer.set_chamber_temperature(max_chamber_temp, true)); // set chamber_temperature
    }

    // Write IMEX mode G-code first (processed above), then machine_start_gcode.
    if (!imex_processed_gcode.empty()) {
        file.writeln(imex_processed_gcode);
        m_cooling_buffer->remember_motion_settings(imex_processed_gcode);
    }

    // Write the custom start G-code
    file.writeln(machine_start_gcode);
    m_cooling_buffer->remember_motion_settings(machine_start_gcode);
    // Mark the end of the machine start g-code so the GCodeProcessor usage-block builder knows where user
    // g-code ends and can start attributing filament/extruder usage. Gated on enable_pre_heating: only the
    // injector fleet (H2D/X2D/H2D-Pro/H2C) emits it; the byte-frozen fleet (X1/P1/A1/H2S, flag false) never
    // does, so their g-code is byte-identical. Without this marker handle_filament_change early-returns and
    // no blocks are built, so this line is what actually activates the pre-heat injector.
    if (m_config.enable_pre_heating.value)
        file.write_format(";%s\n", GCodeProcessor::Machine_Start_GCode_End_Tag.c_str());

    //BBS: gcode writer doesn't know where the real position of extruder is after inserting custom gcode
    m_writer.set_current_position_clear(false);
    m_start_gcode_filament = GCodeProcessor::get_gcode_last_filament(machine_start_gcode);

    if (is_bbl_printers) {
        m_writer.init_extruder(initial_non_support_extruder_id);
        // The start G-code loads this filament into its hotend, so a later change back to that hotend flushes from it.
        this->record_rack_nozzle_filament((int) initial_non_support_extruder_id);
        // add the missing filament start gcode in machine start gcode
        {
            DynamicConfig config;
            config.set_key_value("filament_extruder_id", new ConfigOptionInt((int)(initial_non_support_extruder_id)));
            config.set_key_value("current_filament_id", new ConfigOptionInt((int)(initial_non_support_extruder_id)));
            config.set_key_value("current_extruder_id", new ConfigOptionInt((int) get_extruder_id(initial_non_support_extruder_id)));
            config.set_key_value("current_nozzle_id", new ConfigOptionInt(first_nozzle_id_for_gcode_placeholder(group_result, (int) initial_non_support_extruder_id, (int) get_extruder_id(initial_non_support_extruder_id))));
            config.set_key_value("nozzle_diameter_at_nozzle_id", new ConfigOptionFloats(get_nozzle_diameters_by_nozzle_id(group_result.get())));
            config.set_key_value("nozzle_volume_types", new ConfigOptionStrings(get_nozzle_volume_types_by_nozzle_id(group_result.get())));
            config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
            config.set_key_value("layer_z", new ConfigOptionFloat(m_writer.get_position().z() - m_config.z_offset.value));
            config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
            std::string filament_start_gcode = this->placeholder_parser_process("filament_start_gcode", print.config().filament_start_gcode.get_at(initial_non_support_extruder_id), initial_non_support_extruder_id,&config);
            file.writeln(filament_start_gcode);
            m_cooling_buffer->remember_motion_settings(filament_start_gcode);
            // Mark the first filament used in print. Multi-nozzle printers (H2C) get ";VT%d H%d" where
            // H = dynamic ? nozzle_id : -1; existing single-nozzle printers keep the bare ";VT%d" so their
            // g-code stays byte-identical.
            if (is_multi_nozzle_printer(m_config)) {
                int initial_nozzle_id = -1;
                if (group_result && group_result->is_support_dynamic_nozzle_map()) {
                    auto initial_nozzle = group_result->get_first_nozzle_for_filament(initial_extruder_id);
                    initial_nozzle_id = initial_nozzle ? initial_nozzle->group_id : -1;
                }
                file.write_format(";VT%d H%d\n", initial_extruder_id, initial_nozzle_id);
            } else {
                file.write_format(";VT%d\n", initial_extruder_id);
            }
        }
        // Orca: add missing PA settings for initial filament
        file.write(set_filament_pressure_advance(initial_non_support_extruder_id));
    }

    //flush FanMover buffer to avoid modifying the start gcode if it's manual.
    if (!machine_start_gcode.empty() && this->m_fan_mover.get() != nullptr)
        file.write(this->m_fan_mover.get()->process_gcode("", true));

    // Process filament-specific gcode.
   /* if (has_wipe_tower) {
        // Wipe tower will control the extruder switching, it will call the filament_start_gcode.
    } else {
            DynamicConfig config;
            config.set_key_value("filament_extruder_id", new ConfigOptionInt(int(initial_extruder_id)));
            file.writeln(this->placeholder_parser_process("filament_start_gcode", print.config().filament_start_gcode.values[initial_extruder_id], initial_extruder_id, &config));
    }
*/
    if (is_bbl_printers) {
        this->_print_first_layer_extruder_temperatures(file, print, machine_start_gcode, initial_extruder_id, true);
    }

    // Orca: when air filtration is supported, check if it needs to be activated during printing and set the exhaust fan speed accordingly
    if (m_config.support_air_filtration.value) {
        bool activate_air_filtration_during_print = false;
        int  during_print_exhaust_fan_speed = 0;

        // Orca: when activate_air_filtration is set on any extruder, find and set the highest during_print_exhaust_fan_speed
        for (const auto &extruder : m_writer.extruders()) {
            size_t fi = get_filament_config_index((int)extruder.id());
            if (m_config.activate_air_filtration.get_at(fi) && m_config.activate_air_filtration_during_print.get_at(fi)) {
                activate_air_filtration_during_print = true;
                during_print_exhaust_fan_speed = std::max(during_print_exhaust_fan_speed,
                                                        m_config.during_print_exhaust_fan_speed.get_at(fi));
            }
        }

        if (activate_air_filtration_during_print)
            file.write(m_writer.set_exhaust_fan(during_print_exhaust_fan_speed));
    }

    print.throw_if_canceled();

    // Set other general things.
    file.write(this->preamble());

    // Calculate wiping points if needed
    DoExport::init_ooze_prevention(print, m_ooze_prevention);
    print.throw_if_canceled();

    // Collect custom seam data from all objects.
    std::function<void(void)> throw_if_canceled_func = [&print]() { print.throw_if_canceled(); };
    m_seam_placer.init(print, throw_if_canceled_func);
    // Precise Seam: init() only prepares its warning; issue it here, inside the active export step.
    if (!m_seam_placer.precise_seam_warning().empty())
        print.active_step_add_warning(PrintStateBase::WarningLevel::NON_CRITICAL,
                                      m_seam_placer.precise_seam_warning(),
                                      PrintStateBase::SlicingPreciseSeamWarning);

    // BBS: get path for change filament
    if (m_writer.multiple_extruders) {
        std::vector<Vec2d> points = get_path_of_change_filament(print);
        if (points.size() == 3) {
            travel_point_1 = points[0];
            travel_point_2 = points[1];
            travel_point_3 = points[2];
        }
    }

    // Orca: support extruder priming
    if (! (has_wipe_tower && tower.primes_at_print_start(print.config())))
    {
        // Set initial extruder only after custom start G-code.
        // Ugly hack: Do not set the initial extruder if the extruder is primed using the MMU priming towers at the edge of the print bed.
        file.write(this->set_extruder(initial_extruder_id, 0.));

        // IMEX parallel modes only: emit PA for all secondary active tools.
        // In primary mode, regular tool-change PA handles each tool as it becomes active.
        // In parallel modes no tool changes occur, so every carriage must be addressed
        // explicitly here before printing starts.
        if (!m_imex_parallel_mode.empty() && m_imex_parallel_mode != kImexPrimaryMode
            && !m_config.physical_extruder_map.values.empty()) {
            // initial_physical: pem-translate the print's initial logical extruder so the
            // loop can skip the primary head (which emitted PA via the normal path).
            // Then pem-invert each active physical head back to its first routed filament
            // for the PA setting lookup. Guarded on non-empty pem above.
            // Bounds-checked, not get_at() -- see the note on imex_pem_tool_for in
            // IMEXHelpers.hpp. A clamped initial_physical would skip whichever active head
            // equals pem[0], leaving it with no PA at all.
            const int initial_physical =
                ((int) initial_extruder_id >= 0 &&
                 (int) initial_extruder_id < (int) m_config.physical_extruder_map.values.size())
                    ? m_config.physical_extruder_map.values[(int) initial_extruder_id]
                    : -1;
            // enable_pressure_advance and pressure_advance are indexed by COLUMN, not by
            // filament slot. filament_diameter is one entry per slot and is never
            // variant-expanded, so it is the slot-space bound; translate the slot to its column
            // with get_filament_config_index(), as the second-layer temperature loop below does.
            const int num_pa_filament_slots = (int) print.config().filament_diameter.values.size();
            for (int tool_idx : get_imex_active_tools(print)) {
                // Unlike the second-layer temperature loop, the primary is skipped here:
                // set_extruder() above already emitted its PA with the pem tool qualifier.
                if (tool_idx == initial_physical) continue;
                const int logical = resolve_filament_for_head(
                    m_imex_head_filament_map, m_config.physical_extruder_map, tool_idx);
                // resolve_filament_for_head() answers in pem's index space -- one entry per
                // NOZZLE -- while these two options are indexed per FILAMENT SLOT. The spaces
                // diverge when the printer has more nozzles than the project has filaments, and
                // get_at() would clamp a past-the-end index to filament 0 and pin its PA onto a
                // secondary carriage. Same guard the second-layer temperature loop uses.
                if (logical < 0 || logical >= num_pa_filament_slots) continue;
                const size_t pa_fi = get_filament_config_index(logical);
                if (!print.config().enable_pressure_advance.get_at(pa_fi)) continue;
                file.write(m_writer.set_pressure_advance(
                    print.config().pressure_advance.get_at(pa_fi),
                    tool_idx));
            }
        }
    }

    // Direct output writes are parsed synchronously. Preserve the startup
    // endpoint before the generator establishes its first model-space point,
    // so that first travel can be planned from the position the G-code actually
    // left the machine at rather than the default last_pos value.
    GCodeProcessor::PositionState startup_position = m_processor.get_current_position();
    // ORCA: The layer cooling times the first layer from there too.
    if (startup_position.has_known_xy())
        m_cooling_buffer->reset(startup_position.position);
    const Vec2f plate_offset = m_writer.get_xy_offset();
    startup_position.position.x() += plate_offset.x();
    startup_position.position.y() += plate_offset.y();
    m_pending_start_gcode_position = !m_last_pos_defined && startup_position.has_known_xy() ?
        std::optional<GCodeProcessor::PositionState>(startup_position) : std::nullopt;

    this->m_objsWithBrim.clear();
    m_brim_done = false;

    // Orca: Track brims by instance. When a combined brim is printed, all of
    // its instances are marked done together.
    for (const Print::SkirtBrimGroup& group : print.skirt_brim_groups()) {
        for (const Print::SkirtBrimGroup::Brim& brim : group.brims) {
            if (brim.brim.empty())
                continue;
            for (const ObjectInstanceID& instance : brim.instances)
                this->m_objsWithBrim.insert(instance);
        }
    }
    if (this->m_objsWithBrim.empty()) m_brim_done = true;

    // SoftFever: calib
    if (print.calib_params().mode == CalibMode::Calib_PA_Line) {
        std::string gcode;
        gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Layer_Change, m_writer.is_bbl_printers()) + "\n";
        if ((NOZZLE_CONFIG(outer_wall_acceleration) > 0 && NOZZLE_CONFIG(outer_wall_acceleration) > 0)) {
            gcode += m_writer.set_print_acceleration((unsigned int)floor(NOZZLE_CONFIG(outer_wall_acceleration) + 0.5));
        }

        if (NOZZLE_CONFIG(outer_wall_jerk) > 0) {
            double jerk = NOZZLE_CONFIG(outer_wall_jerk);
            gcode += m_writer.set_jerk_xy(jerk);
        }

        auto params = print.calib_params();

        CalibPressureAdvanceLine pa_test(this);

        // Cap the speed by the volumetric speed of the filament the test prints with, selected above.
        const Extruder *pa_filament = m_writer.filament();
        auto fast_speed = CalibPressureAdvance::find_optimal_PA_speed(print.full_print_config(), pa_test.line_width(), pa_test.height_layer(),
                                                                      int(pa_filament->extruder_id()), pa_filament->config_index());
        auto slow_speed = std::max(10.0, fast_speed / 10.0);
        if (fast_speed < slow_speed + 5)
            fast_speed = slow_speed + 5;

        pa_test.set_speed(fast_speed, slow_speed);
        pa_test.draw_numbers() = print.calib_params().print_numbers;

        // ORCA-Belt: the PA line test draws directly on the build surface in
        // logical bed coordinates — on a belt printer that surface is the
        // belt plane, not the slicing plane.
        const bool belt_world_coords = print.config().belt_printer.value;
        if (belt_world_coords)
            install_belt_kinematics(m_writer, print.config(), /*world_coordinates=*/true);
        gcode += pa_test.generate_test(params.start, params.step, std::llround(std::ceil((params.end - params.start) / params.step)) + 1);
        if (belt_world_coords)
            install_belt_kinematics(m_writer, print.config(), /*world_coordinates=*/false);

        file.write(gcode);
    } else {
        //BBS: open spaghetti detector
        if (is_bbl_printers) {
            // if (print.config().spaghetti_detector.value)
            file.write("M981 S1 P20000 ;open spaghetti detector\n");
        }

        // Do all objects for each layer.
        if (print.config().print_sequence == PrintSequence::ByObject && !has_wipe_tower) {
            size_t finished_objects = 0;
            print_object_instance_sequential_active = first_has_extrude_print_object;
            const PrintObject *prev_object = (*print_object_instance_sequential_active)->print_object;
            for (; print_object_instance_sequential_active != print_object_instances_ordering.end(); ++ print_object_instance_sequential_active) {
                const PrintObject &object = *(*print_object_instance_sequential_active)->print_object;
                if (&object != prev_object || tool_ordering.first_extruder() != final_extruder_id) {
                    auto cached_ordering = use_seq_dynamic_cache ? seq_dynamic_orderings.find(&object) : seq_dynamic_orderings.end();
                    if (cached_ordering != seq_dynamic_orderings.end()) {
                        // Never re-plan a selector object mid-export: the cached plan is what the
                        // published stitched result was built from.
                        tool_ordering = cached_ordering->second;
                    } else {
                        tool_ordering = ToolOrdering(object, final_extruder_id);
                        tool_ordering.sort_and_build_data(object, final_extruder_id);
                    }
                    unsigned int new_extruder_id = tool_ordering.first_extruder();
                    if (new_extruder_id == (unsigned int)-1)
                        // Skip this object.
                        continue;
                    initial_extruder_id = new_extruder_id;
                    final_extruder_id   = tool_ordering.last_extruder();
                    assert(final_extruder_id != (unsigned int)-1);
                }
                print.throw_if_canceled();
                this->set_origin(unscale((*print_object_instance_sequential_active)->shift));
                this->on_set_origin((*print_object_instance_sequential_active)->print_object,
                                    (*print_object_instance_sequential_active)->shift);

                // BBS: prime extruder if extruder change happens before this object instance
                bool prime_extruder = false;
                if (finished_objects > 0) {
                    // Move to the origin position for the copy we're going to print.
                    // This happens before Z goes down to layer 0 again, so that no collision happens hopefully.
                    m_enable_cooling_markers = false; // we're not filtering these moves through CoolingBuffer
                    m_avoid_crossing_perimeters.use_external_mp_once();
                    // BBS. change tool before moving to origin point.
                    if (m_writer.need_toolchange(initial_extruder_id)) {
                        const PrintObjectConfig& object_config = object.config();
                        // A multi-diameter plate printing with a single diameter lays its first layer at that nozzle's height.
                        coordf_t initial_layer_print_height = print.single_diameter_layering_nozzle() > EPSILON ?
                            object.slicing_parameters().first_print_layer_height : print.config().initial_layer_print_height.value;

                        if (m_enable_exclude_object && print.config().support_object_skip_flush.value) {
                            m_filament_instances_code = _encode_label_ids_to_base64({(*print_object_instance_sequential_active)->model_instance->get_labeled_id()});
                        }

                        file.write(this->set_extruder(initial_extruder_id, initial_layer_print_height, true));
                        prime_extruder = true;
                    } else {
                        file.write(this->retract());
                    }
                    double travel_z = m_max_layer_z + m_writer.config.z_hop.get_at(get_filament_config_index((int)initial_extruder_id));
                    // Travel no lower than the change filament G-code left the nozzle, so purge on it doesn't hit the finished objects.
                    if (prime_extruder)
                        travel_z = std::max(travel_z, m_writer.get_position().z());
                    // The change filament G-code can leave the nozzle at a different Z than the writer parsed from it, so write the Z after a filament change.
                    file.write(m_writer.travel_to_z(travel_z, "", prime_extruder));
                    file.write(this->travel_to(Point(0, 0), erNone, "move to origin position for next object"));
                    m_enable_cooling_markers = true;
                    // Disable motion planner when traveling to first object point.
                    m_avoid_crossing_perimeters.disable_once();
                    // Ff we are printing the bottom layer of an object, and we have already finished
                    // another one, set first layer temperatures. This happens before the Z move
                    // is triggered, so machine has more time to reach such temperatures.
                    this->placeholder_parser().set("current_object_idx", int(finished_objects));
                    std::string printing_by_object_gcode = this->placeholder_parser_process("printing_by_object_gcode", print.config().printing_by_object_gcode.value, initial_extruder_id);
                    // Set first layer bed and extruder temperatures, don't wait for it to reach the temperature.
                    this->_print_first_layer_bed_temperature(file, print, printing_by_object_gcode, initial_extruder_id, false);
                    this->_print_first_layer_extruder_temperatures(file, print, printing_by_object_gcode, initial_extruder_id, false);
                    file.writeln(printing_by_object_gcode);
                }
                // Reset the cooling buffer internal state (the current position, feed rate, accelerations).
                m_cooling_buffer->set_current_extruder(initial_extruder_id, get_extruder_id(initial_extruder_id));
                m_cooling_buffer->reset(this->writer().get_position());
                // The belt first-layer band is tracked per object as well: if the previous
                // object ended inside the band, this one has to open its own.
                m_belt_in_band = false;
                // Process all layers of a single object instance (sequential mode) with a parallel pipeline:
                // Generate G-code, run the filters (vase mode, cooling buffer), run the G-code analyser
                // and export G-code into file.
                tool_ordering.cal_most_used_extruder(print.config());
                m_printed_objects.emplace_back(&object);
                this->process_layers(print, tool_ordering, collect_layers_to_print(object, print.config().belt_printer.value), *print_object_instance_sequential_active - object.instances().data(), file,
                                     prime_extruder);
                {
                    // save the flush statitics stored in tool ordering by object
                    print.m_statistics_by_extruder_count.stats_by_single_extruder += tool_ordering.get_filament_change_stats(ToolOrdering::FilamentChangeMode::SingleExt);
                    print.m_statistics_by_extruder_count.stats_by_multi_extruder_best += tool_ordering.get_filament_change_stats(ToolOrdering::FilamentChangeMode::MultiExtBest);
                    print.m_statistics_by_extruder_count.stats_by_multi_extruder_curr += tool_ordering.get_filament_change_stats(ToolOrdering::FilamentChangeMode::MultiExtCurr);
                    // save sorted filament sequences
                    const auto& layer_tools = tool_ordering.layer_tools();
                    for (const auto& lt : layer_tools)
                        m_sorted_layer_filaments.emplace_back(lt.extruders);
                }

                // Orca: disable power loss recovery if it was enabled earlier
                {
                    const auto plr_mode = print.config().enable_power_loss_recovery.value;
                    if (m_second_layer_things_done && plr_mode == PowerLossRecoveryMode::Enable) {
                        file.write(m_writer.enable_power_loss_recovery(PowerLossRecoveryMode::Disable));
                    }
                }
                ++ finished_objects;
                // Flag indicating whether the nozzle temperature changes from 1st to 2nd layer were performed.
                // Reset it when starting another object from 1st layer.
                m_second_layer_things_done = false;
                m_nozzle_temp_transition_done.clear();
                prev_object = &object;
            }
        } else {
            // Sort layers by Z.
            // All extrusion moves with the same top layer height are extruded uninterrupted.
            std::vector<std::pair<coordf_t, std::vector<LayerToPrint>>> layers_to_print = collect_layers_to_print(print);
            // Prusa Multi-Material wipe tower.
            if (has_wipe_tower && ! layers_to_print.empty()) {
                m_wipe_tower.reset(new WipeTowerIntegration(print.config(), print.get_plate_index(), print.get_plate_origin(), *print.wipe_tower_data().priming.get(),
                                                            print.wipe_tower_data().tool_changes, *print.wipe_tower_data().final_purge.get(), print.get_slice_used_filaments(false)));
                m_wipe_tower->set_wipe_tower_depth(print.get_wipe_tower_depth());
                m_wipe_tower->set_wipe_tower_bbx(print.get_wipe_tower_bbx());
                m_wipe_tower->set_rib_offset(print.get_rib_offset());
                //BBS
                file.write(m_writer.travel_to_z(initial_layer_print_height + m_config.z_offset.value, "Move to the first layer height"));

                if (tower.primes_at_print_start(print.config())) {
                    file.write(m_wipe_tower->prime(*this));
                    // Verify, whether the print overaps the priming extrusions.
                    BoundingBoxf bbox_print(get_print_extrusions_extents(print));
                    coordf_t twolayers_printz = ((layers_to_print.size() == 1) ? layers_to_print.front() : layers_to_print[1]).first + EPSILON;
                    for (const PrintObject *print_object : print.objects())
                        bbox_print.merge(get_print_object_extrusions_extents(*print_object, twolayers_printz));
                    bbox_print.merge(get_wipe_tower_extrusions_extents(print, twolayers_printz));
                    BoundingBoxf bbox_prime(get_wipe_tower_priming_extrusions_extents(print));
                    bbox_prime.offset(0.5f);
                    bool overlap = bbox_prime.overlap(bbox_print);

                    if (print.config().gcode_flavor == gcfMarlinLegacy || print.config().gcode_flavor == gcfMarlinFirmware) {
                        file.write(this->retract());
                        file.write("M300 S800 P500\n"); // Beep for 500ms, tone 800Hz.
                        if (overlap) {
                            // Wait for the user to remove the priming extrusions.
                            file.write("M1 Remove priming towers and click button.\n");
                        } else {
                            // Just wait for a bit to let the user check, that the priming succeeded.
                            //TODO Add a message explaining what the printer is waiting for. This needs a firmware fix.
                            file.write("M1 S10\n");
                        }
                    }
                    else {
                        // This is not Marlin, M1 command is probably not supported.
                        if (overlap) {
                           print.active_step_add_warning(PrintStateBase::WarningLevel::CRITICAL,
                               _(L("Your print is very close to the priming regions. "
                                 "Make sure there is no collision.")));
                        } else {
                           // Just continue printing, no action necessary.
                        }
                    }
                }
                print.throw_if_canceled();
            }

            tool_ordering.cal_most_used_extruder(print.config());

            // Process all layers of all objects (non-sequential mode) with a parallel pipeline:
            // Generate G-code, run the filters (vase mode, cooling buffer), run the G-code analyser
            // and export G-code into file.
            this->process_layers(print, tool_ordering, print_object_instances_ordering, layers_to_print, file);
            {
                //save the flush statitics stored in tool ordering
                print.m_statistics_by_extruder_count.stats_by_single_extruder = tool_ordering.get_filament_change_stats(ToolOrdering::FilamentChangeMode::SingleExt);
                print.m_statistics_by_extruder_count.stats_by_multi_extruder_best = tool_ordering.get_filament_change_stats(ToolOrdering::FilamentChangeMode::MultiExtBest);
                print.m_statistics_by_extruder_count.stats_by_multi_extruder_curr = tool_ordering.get_filament_change_stats(ToolOrdering::FilamentChangeMode::MultiExtCurr);
                // save sorted filament sequences
                const auto& layer_tools = tool_ordering.layer_tools();
                for (const auto& lt : layer_tools)
                    m_sorted_layer_filaments.emplace_back(lt.extruders);
            }

            // Orca: disable power loss recovery
            if (m_second_layer_things_done && print.config().enable_power_loss_recovery.value == PowerLossRecoveryMode::Enable) {
                file.write(m_writer.enable_power_loss_recovery(PowerLossRecoveryMode::Disable));
            }
            if (m_wipe_tower)
                // Purge the extruder, pull out the active filament.
                file.write(m_wipe_tower->finalize(*this));
        }
    }
    //BBS: the last retraction
    // Write end commands to file.
    file.write(this->retract(false, true));

    // if needed, write the gcode_label_objects_end
    {
        std::string gcode;
        m_writer.add_object_change_labels(gcode);
        file.write(gcode);
    }

    file.write(m_writer.set_fan(0));
    //BBS: make sure the additional fan is closed when end
    if(m_config.auxiliary_fan.value)
        file.write(m_writer.set_additional_fan(0, m_config.sync_auxiliary_fan_to_second_fan.value));
    if (is_bbl_printers) {
        //BBS: close spaghetti detector
        //Note: M981 is also used to tell xcam the last layer is finished, so we need always send it even if spaghetti option is disabled.
        //if (print.config().spaghetti_detector.value)
        file.write("M981 S0 P20000 ; close spaghetti detector\n");
    }

    // adds tag for processor
    file.write_format(";%s%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, m_writer.is_bbl_printers()).c_str(), ExtrusionEntity::role_to_string(erCustom).c_str());

    // Mark the start of the machine end g-code so the usage-block builder closes its open blocks here and
    // ignores filament changes inside the end g-code. Same enable_pre_heating gate as the start marker →
    // byte-frozen fleet unaffected.
    if (m_config.enable_pre_heating.value)
        file.write_format(";%s\n", GCodeProcessor::Machine_End_GCode_Start_Tag.c_str());

    // Process filament-specific gcode in extruder order.
    {
        DynamicConfig config;
        config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
        //BBS
        config.set_key_value("layer_z",   new ConfigOptionFloat(m_writer.get_position()(2) - m_config.z_offset.value));
        config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
        config.set_key_value("nozzle_diameter_at_nozzle_id", new ConfigOptionFloats(get_nozzle_diameters_by_nozzle_id(group_result.get())));
        config.set_key_value("nozzle_volume_types", new ConfigOptionStrings(get_nozzle_volume_types_by_nozzle_id(group_result.get())));

        if (print.config().single_extruder_multi_material) {
            // Process the filament_end_gcode for the active filament only.
            int extruder_id = m_writer.filament()->id();
            config.set_key_value("filament_extruder_id", new ConfigOptionInt(extruder_id));
            config.set_key_value("current_filament_id", new ConfigOptionInt(extruder_id));
            config.set_key_value("current_extruder_id", new ConfigOptionInt((int) get_extruder_id(extruder_id)));
            config.set_key_value("current_nozzle_id", new ConfigOptionInt(nozzle_id_for_gcode_placeholder(group_result, extruder_id, (int) get_extruder_id(extruder_id), m_layer_index)));
            file.writeln(this->placeholder_parser_process("filament_end_gcode", print.config().filament_end_gcode.get_at(extruder_id), extruder_id, &config));
        } else {
            for (const std::string &end_gcode : print.config().filament_end_gcode.values) {
                int extruder_id = (unsigned int)(&end_gcode - &print.config().filament_end_gcode.values.front());
                config.set_key_value("filament_extruder_id", new ConfigOptionInt(extruder_id));
                config.set_key_value("current_filament_id", new ConfigOptionInt(extruder_id));
                config.set_key_value("current_extruder_id", new ConfigOptionInt((int) get_extruder_id(extruder_id)));
                config.set_key_value("current_nozzle_id", new ConfigOptionInt(nozzle_id_for_gcode_placeholder(group_result, extruder_id, (int) get_extruder_id(extruder_id), m_layer_index)));
                file.writeln(this->placeholder_parser_process("filament_end_gcode", end_gcode, extruder_id, &config));
            }
        }
        file.writeln(this->placeholder_parser_process("machine_end_gcode", print.config().machine_end_gcode, m_writer.filament()->id(), &config));
    }
    file.write(m_writer.update_progress(m_layer_count, m_layer_count, true)); // 100%
    file.write(m_writer.postamble());

    if (activate_chamber_temp_control && max_chamber_temp > 0)
        file.write(m_writer.set_chamber_temperature(0, false));  //close chamber_temperature

    // Orca: when air filtration is supported, check if it needs to be activated after print completion and set the exhaust fan speed accordingly
    if (m_config.support_air_filtration.value) {
        bool activate_air_filtration_on_completion = false;
        int complete_print_exhaust_fan_speed = 0;

        // Orca: when activate_air_filtration is set on any extruder, find and set the highest complete_print_exhaust_fan_speed
        for (const auto& extruder : m_writer.extruders()) {
            size_t fi = get_filament_config_index((int)extruder.id());
            if (m_config.activate_air_filtration.get_at(fi) && m_config.activate_air_filtration_on_completion.get_at(fi)) {
                activate_air_filtration_on_completion = true;
                complete_print_exhaust_fan_speed = std::max(complete_print_exhaust_fan_speed, m_config.complete_print_exhaust_fan_speed.get_at(fi));
            }
        }

        if (activate_air_filtration_on_completion)
            file.write(m_writer.set_exhaust_fan(complete_print_exhaust_fan_speed));
    }

    // adds tags for time estimators
    file.write_format(";%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Last_Line_M73_Placeholder, m_writer.is_bbl_printers()).c_str());
    file.write_format("; EXECUTABLE_BLOCK_END\n\n");

    print.throw_if_canceled();

    // Some firmwares only scan the last N lines for the time estimate, so the stats are written
    // after the config block.
    if (!is_bbl_printers && !skip_config_block) {
        file.write("; CONFIG_BLOCK_START\n");
        std::string full_config;
        append_full_config(print, full_config);
        if (!full_config.empty())
          file.write(full_config);

        // SoftFever: write compatiple info
        file.write_format("; first_layer_bed_temperature = %d\n", compat_first_layer_bed_temp);
        file.write_format("; bed_shape = %s\n", print.full_print_config().opt_serialize("printable_area").c_str());
        file.write_format("; first_layer_temperature = %d\n", compat_first_layer_nozzle_temp);
        file.write_format("; first_layer_height = %.3f\n", print.config().initial_layer_print_height.value);

          //SF TODO
//        file.write_format("; variable_layer_height = %d\n", print.ad.adaptive_layer_height ? 1 : 0);

        file.write("; CONFIG_BLOCK_END\n\n");
    }

    // Get filament stats.
    file.write(DoExport::update_print_stats_and_format_filament_stats(
    	// Const inputs
        has_wipe_tower, print.wipe_tower_data(),
        m_writer.extruders(),
        // Modifies
        print.m_print_statistics,
        // Const input (tool-change fallback for non-wipe-tower prints)
        print.tool_ordering()));
    print.m_print_statistics.initial_tool = initial_extruder_id;
    print.m_print_statistics.initial_no_support_tool = initial_non_support_extruder_id;
    // Set again here: update_print_stats_and_format_filament_stats() above cleared the statistics.
    print.m_print_statistics.printing_filament_types = printing_filament_types;
    if (!is_bbl_printers) {
        file.write_format("; total filament used [g] = %.2lf\n",
            print.m_print_statistics.total_weight);
        file.write_format("; total filament cost = %.2lf\n",
            print.m_print_statistics.total_cost);
        if (print.m_print_statistics.total_toolchanges > 0)
            file.write_format("; total filament change = %i\n",
                print.m_print_statistics.total_toolchanges);
        file.write_format("; total layers count = %i\n", m_layer_count);
        file.write_format(
            ";%s\n",
            GCodeProcessor::reserved_tag(
                GCodeProcessor::ETags::Estimated_Printing_Time_Placeholder, m_writer.is_bbl_printers())
            .c_str());
      file.write("\n");
    }
    file.write("\n");

    print.throw_if_canceled();
}

// export info requested for filament change
void GCode::export_layer_filaments(GCodeProcessorResult* result)
{
    if (result == nullptr)
        return;

    const std::vector<int>filament_map = m_config.filament_map.values; // 1 based
    std::vector<int>prev_filament(m_config.nozzle_diameter.size(), -1);
    for (size_t idx = 0; idx < m_sorted_layer_filaments.size(); ++idx) {
        for (auto f : m_sorted_layer_filaments[idx]) {
            // Mirror the guard in the sibling sequence loop below (the `filament_id < filament_map.size() &&
            // filament_map[filament_id] > 0` check): the H2C dynamic engine can yield a
            // per-layer filament set whose ids fall outside filament_map, or a filament_map value beyond the
            // physical-extruder count (prev_filament is sized nozzle_diameter.size()). Either an unguarded read
            // (filament_map[f], prev_filament[extruder_idx]) or the write below would be out of bounds and
            // corrupt the heap. Skipping such filaments keeps every access in range; on any valid slice the
            // guard never fires, so the shipping/static path is byte-identical.
            if (f >= filament_map.size() || filament_map[f] <= 0)
                continue;
            int extruder_idx = filament_map[f] - 1;
            if (extruder_idx >= (int) prev_filament.size())
                continue;
            if (prev_filament[extruder_idx] != -1 && f != prev_filament[extruder_idx]) {
                std::pair<int, int> from_to_pair = { prev_filament[extruder_idx],f };
                auto iter = result->filament_change_count_map.find(from_to_pair);
                if (iter == result->filament_change_count_map.end())
                    result->filament_change_count_map.emplace(from_to_pair, 1);
                else
                    iter->second += 1;
            }
            prev_filament[extruder_idx] = f;
        }

        // now we do not need sorted data, so we sort the filaments in id order
        auto layer_filaments = m_sorted_layer_filaments[idx];
        std::sort(layer_filaments.begin(), layer_filaments.end());
        auto iter = result->layer_filaments.find(layer_filaments);
        if (iter == result->layer_filaments.end()) {
            result->layer_filaments[layer_filaments].emplace_back(idx, idx);
        }
        else {
            // if layer id is sequential, expand the range
            if (iter->second.back().second == idx - 1)
                iter->second.back().second = idx;
            else
                iter->second.emplace_back(idx, idx);
        }
    }

    result->filament_change_sequence.clear();
    result->nozzle_change_sequence.clear();

    int prev_sequence_filament = -1;
    int prev_sequence_nozzle = -1;
    for (size_t layer_idx = 0; layer_idx < m_sorted_layer_filaments.size(); ++layer_idx) {
        for (unsigned int filament_id : m_sorted_layer_filaments[layer_idx]) {
            int nozzle_id = 0;
            if (filament_id < filament_map.size() && filament_map[filament_id] > 0)
                nozzle_id = filament_map[filament_id] - 1;
            if (prev_sequence_nozzle != nozzle_id || prev_sequence_filament != static_cast<int>(filament_id)) {
                result->nozzle_change_sequence.emplace_back(static_cast<unsigned int>(nozzle_id));
                result->filament_change_sequence.emplace_back(filament_id);
                prev_sequence_nozzle = nozzle_id;
                prev_sequence_filament = static_cast<int>(filament_id);
            }
        }
    }

    result->used_mixed_filaments = m_print->get_slice_used_mixed_filaments();

    result->optimal_assignment.clear();
    result->optimal_assignment.reserve(filament_map.size());
    for (int nozzle_id : filament_map)
        result->optimal_assignment.emplace_back(nozzle_id > 0 ? nozzle_id - 1 : 0);
}

//BBS
void GCode::check_placeholder_parser_failed()
{
    if (! m_placeholder_parser_integration.failed_templates.empty()) {
        // G-code export proceeded, but some of the PlaceholderParser substitutions failed.
        std::string msg = Slic3r::format(_(L("Failed to generate G-code for invalid custom G-code.\n\n")));
        for (const auto &name_and_error : m_placeholder_parser_integration.failed_templates)
            msg += name_and_error.first + " " + name_and_error.second + "\n";
        msg += Slic3r::format(_(L("Please check the custom G-code or use the default custom G-code.")));
        throw Slic3r::PlaceholderParserError(msg);
    }
}

size_t GCode::cur_extruder_index() const
{
    //TODO: check if the function is duplicated
    //just return m_writer.filament()->extruder_id()
    return get_extruder_id(m_writer.filament()->id());
}

size_t GCode::get_extruder_id(unsigned int filament_id) const
{
    if (m_print) {
        return m_print->get_extruder_id(filament_id);
    }
    return 0;
}

size_t GCode::get_filament_config_index(int filament_id) const
{
    if (m_print)
        return m_filament_index_cache.get(filament_id, m_cur_layer_idx, m_print->config_index_generation(),
                                          [&] { return m_print->get_filament_config_indx(filament_id, m_cur_layer_idx); });
    // Orca: without a Print the filament-indexed arrays are unexpanded, so the
    // filament id itself is the only meaningful column.
    return filament_id;
}

size_t GCode::get_filament_config_index(int filament_id, size_t layer_id) const
{
    // Orca: uncached, as the stages after the generator run concurrently with it.
    return m_print ? m_print->get_filament_config_indx(filament_id, (int) layer_id, false) : filament_id;
}

size_t GCode::get_nozzle_config_index(int filament_id) const
{
    if (m_print)
        return m_nozzle_index_cache.get(filament_id, m_cur_layer_idx, m_print->config_index_generation(),
                                        [&] { return m_print->get_nozzle_config_index(filament_id, m_cur_layer_idx); });
    // Orca: same reasoning; degenerate to the filament's extruder column.
    return get_extruder_id(filament_id);
}

namespace {
struct PrecomputedLayer
{
    size_t                                    index{size_t(-1)}; // size_t(-1) for the empty layer after the last
    std::vector<PrecomputedOverhangLayer>     overhang_layers;
};
} // namespace

// Whether process_layer() prepares the overhang estimator for `layer`. Any filament may print the layer, and
// process_layer() prepares it before the layer's tool changes, so a region's overhang speed counts if it is enabled for
// any nozzle.
static bool prepares_overhang_estimator(const Layer &layer, bool overhang_fan)
{
    const LayerRegionPtrs &regions = layer.regions();
    return std::any_of(regions.begin(), regions.end(), [overhang_fan](const LayerRegion *region) {
        return region->has_extrusions() &&
            (overhang_fan || any_enabled(region->region().config().enable_overhang_speed));
    });
}

// Orca: The line the nozzle follows along `path`. The chords kept for wiping can lie well inside the printed arc, so
// follow the arc, with an error below half a rounding unit of the percentage tag.
static Polyline printed_centerline(const ExtrusionPath &path, bool allow_arcs)
{
    const Polyline3 &polyline = path.polyline;
    if (!allow_arcs || path.z_contoured || polyline.fitting_result.empty())
        return polyline.to_polyline();

    Polyline centerline;
    size_t next = 0;
    for (const PathFittingData &segment : polyline.fitting_result) {
        if (segment.path_type != EMovePathType::Arc_move_cw && segment.path_type != EMovePathType::Arc_move_ccw)
            continue;
        const ArcSegment &arc = segment.arc_data;
        if (!arc.is_valid() || arc.length <= 0. || arc.radius <= 0. ||
            segment.end_point_index >= polyline.points.size() || segment.start_point_index >= segment.end_point_index)
            continue;
        while (next <= segment.start_point_index)
            centerline.points.push_back(polyline.points[next++].to_point());
        const double sweep = std::min(arc.length / arc.radius, 2. * PI);
        const size_t steps = Geometry::ArcWelder::arc_discretization_steps(
            double(arc.radius), sweep, scale_(0.00025 * path.width));
        const double step = (arc.direction == ArcDirection::Arc_Dir_CW ? -sweep : sweep) / steps;
        for (size_t i = 1; i < steps; ++i) {
            const double angle = arc.polar_start_theta + step * i;
            centerline.points.emplace_back(arc.center.x() + arc.radius * std::cos(angle),
                                           arc.center.y() + arc.radius * std::sin(angle));
        }
        next = segment.end_point_index;
    }
    while (next < polyline.points.size())
        centerline.points.push_back(polyline.points[next++].to_point());
    return centerline;
}

// Orca: Measure surfaces and external bridges against printed beads. Slice outlines include the empty space
// inside sparse infill, so use the widths of the lower layer's extrusion paths. Offsetting and uniting a whole layer of
// infill is slow: with `measured`, take only the parts of the beads that its surfaces and external bridges can reach.
std::shared_ptr<const AABBTreeLines::LinesDistancer<Linef3>> infill_support_footprint(
    const Layer *layer, bool allow_arcs, const Layer *measured)
{
    Polylines measured_lines;
    float measured_width = 0.f;
    if (measured != nullptr) {
        const auto add_measured = [&](const ExtrusionPath &path) {
            if (!overhang_uses_printed_footprint(path.role()) || path.polyline.points.size() < 2)
                return;
            measured_width = std::max(measured_width, path.width);
            measured_lines.push_back(printed_centerline(path, allow_arcs));
            // A speed or fan change along a fitted path prints its chords.
            if (!path.polyline.fitting_result.empty())
                measured_lines.push_back(path.polyline.to_polyline());
        };
        for (const LayerRegion *region : measured->regions()) {
            for_each_extrusion_path(region->perimeters, add_measured);
            for_each_extrusion_path(region->fills, add_measured);
        }
    }
    EdgeGrid::Grid measured_cells;
    if (!measured_lines.empty())
        measured_cells.create({}, measured_lines, scale_(1.));
    const auto reached = [&](const Point &a, const Point &b, float width) {
        bool found = false;
        auto visitor = [&](coord_t row, coord_t col) {
            const auto edges = measured_cells.cell_data_range(row, col);
            found = edges.first != edges.second;
            return !found;
        };
        if (measured_lines.empty())
            return false;
        // The square joins of a bead's outline stick out past half its width.
        const double reach = scale_(0.5 * measured_width + width + EPSILON);
        // Long lines in pieces: the box around a diagonal one would cover most of the layer.
        const Vec2d  line   = (b - a).cast<double>();
        const size_t pieces = 1 + size_t(line.norm() / scale_(5.));
        for (size_t i = 0; i < pieces && !found; ++i) {
            const Point from = a + (line * (double(i) / pieces)).cast<coord_t>();
            const Point to   = a + (line * (double(i + 1) / pieces)).cast<coord_t>();
            BoundingBox box(from.cwiseMin(to), from.cwiseMax(to));
            box.offset(reach);
            measured_cells.visit_cells_intersecting_box(box, visitor);
        }
        return found;
    };

    Polygons covered;
    const auto add_path = [&](const ExtrusionPath &path) {
        if (path.is_force_no_extrusion() || path.mm3_per_mm <= 0.0 || path.width <= EPSILON)
            return;
        Polyline  centerline = printed_centerline(path, allow_arcs);
        Polylines runs;
        if (measured == nullptr)
            runs.push_back(std::move(centerline));
        else {
            bool in_run = false;
            for (size_t i = 1; i < centerline.size(); ++i) {
                const Point &a = centerline.points[i - 1];
                const Point &b = centerline.points[i];
                const bool   was_in_run = std::exchange(in_run, reached(a, b, path.width));
                if (in_run && !was_in_run)
                    runs.emplace_back(Points{a});
                if (in_run)
                    runs.back().points.push_back(b);
            }
        }
        // A bead extends past its centerline endpoints. Butt caps leave artificial gaps at seams.
        if (!runs.empty())
            polygons_append(covered, offset(runs, float(scale_(path.width / 2)), DefaultLineJoinType,
                                            DefaultLineMiterLimit, etOpenRound, scale_(0.00025 * path.width)));
    };
    if (layer != nullptr)
        for (const LayerRegion *region : layer->regions()) {
            for_each_extrusion_path(region->perimeters, add_path);
            for_each_extrusion_path(region->fills, add_path);
        }
    return std::make_shared<const AABBTreeLines::LinesDistancer<Linef3>>(to_unscaled_linesf3(union_ex(covered)));
}

std::vector<PrecomputedOverhangLayer> precompute_overhang_layers(const std::vector<GCode::LayerToPrint> &layers, bool overhang_fan,
                                                                 bool metadata, bool allow_arcs)
{
    std::vector<PrecomputedOverhangLayer> out;
    for (const GCode::LayerToPrint &layer : layers) {
        if (layer.object_layer == nullptr || layer.object_layer->lower_layer == nullptr)
            continue;
        // Overhang metadata measures every layer with extrusions, the speed and fan estimate only the layers
        // process_layer() prepares it for. Only those need its distances and curled edges.
        const bool speed_data = prepares_overhang_estimator(*layer.object_layer, overhang_fan);
        if (!speed_data && !(metadata && prepares_overhang_estimator(*layer.object_layer, true)))
            continue;
        const LayerRegionPtrs &regions = layer.object_layer->regions();
        const bool curled_lines = std::any_of(regions.begin(), regions.end(), [](const LayerRegion *region) {
            return any_enabled(region->region().config().slowdown_for_curled_perimeters);
        });
        out.push_back(precompute_overhang_layer(layer.original_object, *layer.object_layer, curled_lines, metadata, speed_data, allow_arcs));
    }
    return out;
}

// Hands out the index of each layer to process_layers(), then computes the layers' overhang data in parallel.
template<typename LayersAt>
static auto precomputed_layers_source(size_t &next_index, size_t layer_count, bool nop_layer, bool overhang_fan,
                                      bool metadata, bool allow_arcs, LayersAt layers_at)
{
    return tbb::make_filter<void, PrecomputedLayer>(slic3r_tbb_filtermode::serial_in_order,
               [&next_index, layer_count, nop_layer](tbb::flow_control &fc) -> PrecomputedLayer {
                   if (next_index < layer_count)
                       return {next_index++};
                   // The pressure equalizer returns one layer back, so it gets an empty layer after the last.
                   if (next_index == layer_count + (nop_layer ? 1 : 0))
                       fc.stop();
                   else
                       ++next_index;
                   return {};
               }) &
           tbb::make_filter<PrecomputedLayer, PrecomputedLayer>(slic3r_tbb_filtermode::parallel,
               [layers_at, overhang_fan, metadata, allow_arcs](PrecomputedLayer layer) -> PrecomputedLayer {
                   if (layer.index != size_t(-1))
                       layer.overhang_layers = precompute_overhang_layers(layers_at(layer.index), overhang_fan, metadata, allow_arcs);
                   return layer;
               });
}

// Reads the layers to cool in order, slows them down in parallel, and applies the slowdown and the fan speeds in order.
static auto cooled_layers(CoolingBuffer &cooling_buffer)
{
    using Layer = std::shared_ptr<CoolingLayer>;
    return tbb::make_filter<LayerResult, Layer>(slic3r_tbb_filtermode::serial_in_order,
               [&cooling_buffer](LayerResult in) -> Layer {
                   if (in.nop_layer_result)
                       return {};
                   return cooling_buffer.read_layer(std::move(in.gcode), in.layer_id, in.cooling_buffer_flush);
               }) &
           tbb::make_filter<Layer, Layer>(slic3r_tbb_filtermode::parallel,
               [&cooling_buffer](Layer layer) -> Layer {
                   if (layer)
                       cooling_buffer.slow_down_layer(*layer);
                   return layer;
               }) &
           tbb::make_filter<Layer, std::string>(slic3r_tbb_filtermode::serial_in_order,
               [&cooling_buffer](Layer layer) -> std::string {
                   return layer ? cooling_buffer.write_layer(*layer) : std::string();
               });
}

// Parses the G-code of the layers in parallel, then estimates their time in order, and last writes them and adds up the
// masses of their extrusions in order.
template<typename OutputStream>
static auto layers_output(OutputStream &output_stream)
{
    using Parsed = GCodeReader::ParsedBuffer;
    using Masses = std::vector<GCodeProcessor::ExtrusionMass>;
    struct Estimated
    {
        Parsed gcode;
        Masses masses;
    };
    // The masses and the preview moves of a layer take megabytes. This spares the estimate, the slowest stage, from waiting for
    // new memory: it reuses the memory of the masses already added up, and the parallel stage prepares the memory of the moves.
    struct SpareMemory
    {
        tbb::concurrent_queue<Masses> masses;
        SpareBlocks                   moves{GCodeProcessorResult::MOVES_PER_BLOCK * sizeof(GCodeProcessorResult::MoveVertex)};
        std::atomic<size_t>           lines_ahead{0};
    };
    auto spare = std::make_shared<SpareMemory>();
    return tbb::make_filter<std::string, Parsed>(slic3r_tbb_filtermode::parallel,
               [spare](std::string gcode) {
                   Parsed parsed(std::move(gcode));
                   // A line adds up to three moves: its own, and one at each change of its actual speed.
                   spare->moves.prepare((spare->lines_ahead += parsed.lines_count()) * 3 / GCodeProcessorResult::MOVES_PER_BLOCK);
                   return parsed;
               }) &
           tbb::make_filter<Parsed, Estimated>(slic3r_tbb_filtermode::serial_in_order,
               [&output_stream, spare](Parsed gcode) {
                   Masses masses;
                   spare->masses.try_pop(masses);
                   output_stream.estimate(gcode, masses, spare->moves);
                   spare->lines_ahead -= gcode.lines_count();
                   return Estimated{std::move(gcode), std::move(masses)};
               }) &
           tbb::make_filter<Estimated, void>(slic3r_tbb_filtermode::serial_in_order,
               [&output_stream, spare](Estimated layer) {
                   output_stream.write_estimated(layer.gcode, layer.masses);
                   spare->masses.push(std::move(layer.masses));
               });
}

// Whether the overhang fan can switch on for any filament.
static bool overhang_fan_enabled(const PrintConfig &config, bool cooling_markers)
{
    return cooling_markers && any_enabled(config.enable_overhang_bridge_fan);
}

// Process all layers of all objects (non-sequential mode) with a parallel pipeline:
// Generate G-code, run the filters (vase mode, cooling buffer), run the G-code analyser
// and export G-code into file.
void GCode::process_layers(
    const Print                                                         &print,
    const ToolOrdering                                                  &tool_ordering,
    const std::vector<const PrintInstance*>                             &print_object_instances_ordering,
    const std::vector<std::pair<coordf_t, std::vector<LayerToPrint>>>   &layers_to_print,
    GCodeOutputStream                                                   &output_stream)
{
    // The pipeline is variable: The vase mode filter is optional.
    size_t layer_to_print_idx = 0;
    const auto source = precomputed_layers_source(layer_to_print_idx, layers_to_print.size(), m_pressure_equalizer != nullptr,
        overhang_fan_enabled(print.config(), m_enable_cooling_markers), print.config().gcode_overhangs, !should_disable_arc_fitting(),
        [&layers_to_print](size_t index) -> const std::vector<LayerToPrint> & { return layers_to_print[index].second; });
    const auto generator = tbb::make_filter<PrecomputedLayer, LayerResult>(slic3r_tbb_filtermode::serial_in_order,
        [this, &print, &tool_ordering, &print_object_instances_ordering, &layers_to_print](PrecomputedLayer precomputed) -> LayerResult {
            if (precomputed.index == size_t(-1))
                return LayerResult::make_nop_layer_result();
            const std::pair<coordf_t, std::vector<LayerToPrint>>& layer = layers_to_print[precomputed.index];
            const LayerTools& layer_tools = tool_ordering.tools_for_layer(layer.first);
            print.set_status(80, Slic3r::format(_(L("Generating G-code: layer %1%")), std::to_string(precomputed.index + 1)));
            // A layer that joined the tower layer below continues it.
            if (m_wipe_tower && layer_tools.has_wipe_tower) {
                if (layer_tools.joins_wipe_tower_layer_below())
                    m_wipe_tower->join_layer();
                else
                    m_wipe_tower->next_layer();
            }
            //BBS
            check_placeholder_parser_failed();
            print.throw_if_canceled();
            m_extrusion_quality_estimator.set_precomputed_layers(std::move(precomputed.overhang_layers));
            return this->process_layer(print, layer.second, layer_tools, &layer == &layers_to_print.back(), &print_object_instances_ordering, tool_ordering.get_most_used_extruder(), size_t(-1));
        });
    const auto spiral_mode = tbb::make_filter<LayerResult, LayerResult>(slic3r_tbb_filtermode::serial_in_order,
        [&spiral_mode = *this->m_spiral_vase.get(), &layers_to_print](LayerResult in) -> LayerResult {
        	if (in.nop_layer_result)
                return in;

            spiral_mode.set_layer_params(in.spiral_params.smooth_spiral, in.spiral_params.max_xy_smoothing,
                in.spiral_params.starting_flow_ratio, in.spiral_params.finishing_flow_ratio,
                in.spiral_params.filter_short_extrusions);
            spiral_mode.enable(in.spiral_vase_enable);
            bool last_spiral_layer = in.spiral_vase_zone_last || in.layer_id == layers_to_print.size() - 1;
            LayerResult out = in;
            out.gcode = spiral_mode.process_layer(std::move(in.gcode), last_spiral_layer);
            return out;
        });
    const auto pressure_equalizer = tbb::make_filter<LayerResult, LayerResult>(slic3r_tbb_filtermode::serial_in_order,
        [pressure_equalizer = this->m_pressure_equalizer.get()](LayerResult in) -> LayerResult {
            return pressure_equalizer->process_layer(std::move(in));
        });
    const auto cooling = cooled_layers(*m_cooling_buffer);
    const auto pa_processor_filter = tbb::make_filter<std::string, std::string>(slic3r_tbb_filtermode::serial_in_order,
            [&pa_processor = *this->m_pa_processor](std::string in) -> std::string {
                return pa_processor.process_layer(std::move(in));
            }
        );
    
    const auto output = layers_output(output_stream);

    const auto fan_mover = tbb::make_filter<std::string, std::string>(slic3r_tbb_filtermode::serial_in_order,
            [&fan_mover = this->m_fan_mover, &config = this->config(), &writer = this->m_writer](std::string in)->std::string {

        CNumericLocalesSetter locales_setter;

        if (config.fan_speedup_time.value != 0 || config.fan_kickstart.value > 0) {
            if (fan_mover.get() == nullptr)
                fan_mover.reset(new Slic3r::FanMover(
                    writer,
                    std::abs((float)config.fan_speedup_time.value),
                    config.fan_speedup_time.value > 0,
                    config.use_relative_e_distances.value,
                    config.fan_speedup_overhangs.value,
                    (float)config.fan_kickstart.value));
            //flush as it's a whole layer
            return fan_mover->process_gcode(in, true);
        }
        return in;
    });

    // The pipeline elements are joined using const references, thus no copying is performed.
    if (m_spiral_vase && m_pressure_equalizer)
        tbb::parallel_pipeline(12, source & generator & spiral_mode & pressure_equalizer & cooling & fan_mover & output);
    else if (m_spiral_vase)
    	tbb::parallel_pipeline(12, source & generator & spiral_mode & cooling & fan_mover & output);
    else if	(m_pressure_equalizer)
        tbb::parallel_pipeline(12, source & generator & pressure_equalizer & cooling & fan_mover & pa_processor_filter & output);
    else
    	tbb::parallel_pipeline(12, source & generator & cooling & fan_mover & pa_processor_filter & output);
    // The estimator's precomputed data points into this print's layers.
    m_extrusion_quality_estimator.set_precomputed_layers({});

}

// Process all layers of a single object instance (sequential mode) with a parallel pipeline:
// Generate G-code, run the filters (vase mode, cooling buffer), run the G-code analyser
// and export G-code into file.
void GCode::process_layers(
    const Print                             &print,
    const ToolOrdering                      &tool_ordering,
    std::vector<LayerToPrint>                layers_to_print,
    const size_t                             single_object_idx,
    GCodeOutputStream                       &output_stream,
    // BBS
    const bool                               prime_extruder)
{
    // The pipeline is variable: The vase mode filter is optional.
    size_t layer_to_print_idx = 0;
    const auto source = precomputed_layers_source(layer_to_print_idx, layers_to_print.size(), m_pressure_equalizer != nullptr,
        overhang_fan_enabled(print.config(), m_enable_cooling_markers), print.config().gcode_overhangs, !should_disable_arc_fitting(),
        [&layers_to_print](size_t index) { return std::vector<LayerToPrint>{layers_to_print[index]}; });
    const auto generator = tbb::make_filter<PrecomputedLayer, LayerResult>(slic3r_tbb_filtermode::serial_in_order,
        [this, &print, &tool_ordering, &layers_to_print, single_object_idx, prime_extruder](PrecomputedLayer precomputed) -> LayerResult {
            if (precomputed.index == size_t(-1))
                return LayerResult::make_nop_layer_result();
            LayerToPrint &layer = layers_to_print[precomputed.index];
            print.set_status(80, Slic3r::format(_(L("Generating G-code: layer %1%")), std::to_string(precomputed.index + 1)));
            //BBS
            check_placeholder_parser_failed();
            print.throw_if_canceled();
            m_extrusion_quality_estimator.set_precomputed_layers(std::move(precomputed.overhang_layers));
            return this->process_layer(print, { std::move(layer) }, tool_ordering.tools_for_layer(layer.print_z()), &layer == &layers_to_print.back(), nullptr, tool_ordering.get_most_used_extruder(), single_object_idx, prime_extruder);
        });
    const auto spiral_mode = tbb::make_filter<LayerResult, LayerResult>(slic3r_tbb_filtermode::serial_in_order,
        [&spiral_mode = *this->m_spiral_vase.get(), &layers_to_print](LayerResult in)->LayerResult {
            if (in.nop_layer_result)
                return in;
            spiral_mode.set_layer_params(in.spiral_params.smooth_spiral, in.spiral_params.max_xy_smoothing,
                in.spiral_params.starting_flow_ratio, in.spiral_params.finishing_flow_ratio,
                in.spiral_params.filter_short_extrusions);
            spiral_mode.enable(in.spiral_vase_enable);
            bool last_spiral_layer = in.spiral_vase_zone_last || in.layer_id == layers_to_print.size() - 1;
            LayerResult out = in;
            out.gcode = spiral_mode.process_layer(std::move(in.gcode), last_spiral_layer);
            return out;
        });
    const auto pressure_equalizer = tbb::make_filter<LayerResult, LayerResult>(slic3r_tbb_filtermode::serial_in_order,
        [pressure_equalizer = this->m_pressure_equalizer.get()](LayerResult in) -> LayerResult {
             return pressure_equalizer->process_layer(std::move(in));
        });
    const auto cooling = cooled_layers(*m_cooling_buffer);
    const auto pa_processor_filter = tbb::make_filter<std::string, std::string>(slic3r_tbb_filtermode::serial_in_order,
        [&pa_processor = *this->m_pa_processor](std::string in) -> std::string {
            return pa_processor.process_layer(std::move(in));
        }
    );
    
    const auto output = layers_output(output_stream);

    const auto fan_mover = tbb::make_filter<std::string, std::string>(slic3r_tbb_filtermode::serial_in_order,
        [&fan_mover = this->m_fan_mover, &config = this->config(), &writer = this->m_writer](std::string in)->std::string {

        if (config.fan_speedup_time.value != 0 || config.fan_kickstart.value > 0) {
            if (fan_mover.get() == nullptr)
                fan_mover.reset(new Slic3r::FanMover(
                    writer,
                    std::abs((float)config.fan_speedup_time.value),
                    config.fan_speedup_time.value > 0,
                    config.use_relative_e_distances.value,
                    config.fan_speedup_overhangs.value,
                    (float)config.fan_kickstart.value));
            //flush as it's a whole layer
            return fan_mover->process_gcode(in, true);
        }
        return in;
    });

    // The pipeline elements are joined using const references, thus no copying is performed.
    if (m_spiral_vase && m_pressure_equalizer)
        tbb::parallel_pipeline(12, source & generator & spiral_mode & pressure_equalizer & cooling & fan_mover & output);
    else if (m_spiral_vase)
    	tbb::parallel_pipeline(12, source & generator & spiral_mode & cooling & fan_mover & output);
    else if	(m_pressure_equalizer)
        tbb::parallel_pipeline(12, source & generator & pressure_equalizer & cooling & fan_mover & pa_processor_filter & output);
    else
    	tbb::parallel_pipeline(12, source & generator & cooling & fan_mover & pa_processor_filter & output);
    // The estimator's precomputed data points into this print's layers.
    m_extrusion_quality_estimator.set_precomputed_layers({});
}

std::string GCode::placeholder_parser_process(const std::string &name, const std::string &templ, unsigned int current_filament_id, const DynamicConfig *config_override)
{
    // Orca: Added CMake config option since debug is rarely used in current workflow.
    // Also changed from throwing error immediately to storing messages till slicing is completed
    // to raise all errors at the same time.
#if ORCA_CHECK_GCODE_PLACEHOLDERS
    if (config_override) {
        const auto& custom_gcode_placeholders = custom_gcode_specific_placeholders();

        // 1-st check: custom G-code "name" have to be present in s_CustomGcodeSpecificPlaceholders;
        //if (custom_gcode_placeholders.count(name) > 0) {
        //    const auto& placeholders = custom_gcode_placeholders.at(name);
        if (auto it = custom_gcode_placeholders.find(name); it != custom_gcode_placeholders.end()) {
            const auto& placeholders = it->second;

            for (const std::string& key : config_override->keys()) {
                // 2-nd check: "key" have to be present in s_CustomGcodeSpecificPlaceholders for "name" custom G-code ;
                if (std::find(placeholders.begin(), placeholders.end(), key) == placeholders.end()) {
                    auto& vector = m_placeholder_error_messages[name + " - option not specified for custom gcode type (s_CustomGcodeSpecificPlaceholders)"];
                    if (std::find(vector.begin(), vector.end(), key) == vector.end())
                        vector.emplace_back(key);
                }
                // 3-rd check: "key" have to be present in CustomGcodeSpecificConfigDef for "key" placeholder;
                if (!custom_gcode_specific_config_def.has(key)) {
                    auto& vector = m_placeholder_error_messages[name + " - option has no definition (CustomGcodeSpecificConfigDef)"];
                    if (std::find(vector.begin(), vector.end(), key) == vector.end())
                        vector.emplace_back(key);
                }
            }
        }
        else {
            auto& vector = m_placeholder_error_messages[name + " - gcode type not found in s_CustomGcodeSpecificPlaceholders"];
            if (vector.empty())
                vector.emplace_back("");
        }
    }
#endif

PlaceholderParserIntegration &ppi = m_placeholder_parser_integration;
    try {
        ppi.update_from_gcodewriter(m_writer);
        std::string output = ppi.parser.process(templ, current_filament_id, config_override, &ppi.output_config, &ppi.context);
        ppi.validate_output_vector_variables();
        const CustomGCodeMotionStateChanges motion_state_changes = custom_gcode_motion_state_changes(output);
        if (motion_state_changes.acceleration)
            m_writer.invalidate_acceleration();
        if (motion_state_changes.jerk)
            m_writer.invalidate_jerk();

        if (const std::vector<double> &pos = ppi.opt_position->values; ppi.position != pos) {
            // Update G-code writer.
            m_writer.set_position({ pos[0], pos[1], pos[2] });
            this->set_last_pos(this->gcode_to_point({ pos[0], pos[1] }));
        }

        for (const Extruder &e : m_writer.extruders()) {
            unsigned int eid = e.id();
            assert(eid < ppi.num_extruders);
            if ( eid < ppi.num_extruders) {
                if (! m_writer.config.use_relative_e_distances && ! is_approx(ppi.e_position[eid], ppi.opt_e_position->values[eid]))
                    const_cast<Extruder&>(e).set_position(ppi.opt_e_position->values[eid]);
                if (! is_approx(ppi.e_retracted[eid], ppi.opt_e_retracted->values[eid]) || 
                    ! is_approx(ppi.e_restart_extra[eid], ppi.opt_e_restart_extra->values[eid]))
                    const_cast<Extruder&>(e).set_retracted(ppi.opt_e_retracted->values[eid], ppi.opt_e_restart_extra->values[eid]);
            }
        }

        return output;
    } 
    catch (std::runtime_error &err) 
    {
        // Collect the names of failed template substitutions for error reporting.
        auto it = ppi.failed_templates.find(name);
        if (it == ppi.failed_templates.end())
            // Only if there was no error reported for this template, store the first error message into the map to be reported.
            // We don't want to collect error message for each and every occurence of a single custom G-code section.
            ppi.failed_templates.insert(it, std::make_pair(name, std::string(err.what())));
        // Insert the macro error message into the G-code.
        return
            std::string("\n!!!!! Failed to process the custom G-code template ") + name + "\n" +
            err.what() +
            "!!!!! End of an error report for the custom G-code template " + name + "\n\n";
    }
}


// Print the machine envelope G-code for the Marlin firmware based on the "machine_max_xxx" parameters.
// Do not process this piece of G-code by the time estimator, it already knows the values through another sources.
void GCode::print_machine_envelope(GCodeOutputStream &file, Print &print)
{
    const auto flavor = print.config().gcode_flavor.value;
    if ((flavor == gcfMarlinLegacy || flavor == gcfMarlinFirmware || flavor == gcfRepRapFirmware) &&
        print.config().emit_machine_limits_to_gcode.value == true) {

        // Get all physical tool ids current print will use
        std::unordered_set<unsigned int> used_extruders;
        for (const auto& extruder : m_writer.extruders()) {
            used_extruders.insert(extruder.extruder_id());
        }

        // Get the max limit value among used extruders
        auto get_max_value = [&used_extruders](const std::string key, const ConfigOptionFloats& v) { 
            unsigned int stride = 1;
            if (printer_options_with_variant_2.count(key) > 0) {
                stride = 2;
            }

            double value = std::numeric_limits<double>::lowest();
            for (unsigned int extruder : used_extruders) {
                value = std::max(value, v.values[extruder * stride]);
            }

            assert(value > std::numeric_limits<double>::lowest());
            return value;
        };
#define MAX_LIMIT(OPT) get_max_value(#OPT, print.config().OPT)

        int factor = flavor == gcfRepRapFirmware ? 60 : 1; // RRF M203 and M566 are in mm/min
        file.write_format("M201 X%d Y%d Z%d E%d\n",
            int(MAX_LIMIT(machine_max_acceleration_x) + 0.5),
            int(MAX_LIMIT(machine_max_acceleration_y) + 0.5),
            int(MAX_LIMIT(machine_max_acceleration_z) + 0.5),
            int(MAX_LIMIT(machine_max_acceleration_e) + 0.5));
        file.write_format("M203 X%d Y%d Z%d E%d\n",
            int(MAX_LIMIT(machine_max_speed_x) * factor + 0.5),
            int(MAX_LIMIT(machine_max_speed_y) * factor + 0.5),
            int(MAX_LIMIT(machine_max_speed_z) * factor + 0.5),
            int(MAX_LIMIT(machine_max_speed_e) * factor + 0.5));

        // Now M204 - acceleration. This one is quite hairy thanks to how Marlin guys care about
        // Legacy Marlin should export travel acceleration the same as printing acceleration.
        // MarlinFirmware has the two separated.
        int travel_acc = flavor == gcfMarlinLegacy
                       ? int(MAX_LIMIT(machine_max_acceleration_extruding) + 0.5)
                       : int(MAX_LIMIT(machine_max_acceleration_travel) + 0.5);
        if (flavor == gcfRepRapFirmware)
            file.write_format("M204 P%d T%d ; sets acceleration (P, T), mm/sec^2\n",
                int(MAX_LIMIT(machine_max_acceleration_extruding) + 0.5),
                travel_acc);
        else if (flavor == gcfMarlinFirmware)
            // New Marlin uses M204 P[print] R[retract] T[travel]
            file.write_format("M204 P%d R%d T%d ; sets acceleration (P, T) and retract acceleration (R), mm/sec^2\n",
                int(MAX_LIMIT(machine_max_acceleration_extruding) + 0.5),
                int(MAX_LIMIT(machine_max_acceleration_retracting) + 0.5),
                int(MAX_LIMIT(machine_max_acceleration_travel) + 0.5));
        else
            file.write_format("M204 P%d R%d T%d\n",
                int(MAX_LIMIT(machine_max_acceleration_extruding) + 0.5),
                int(MAX_LIMIT(machine_max_acceleration_retracting) + 0.5),
                travel_acc);

        assert(is_decimal_separator_point());
        file.write_format(flavor == gcfRepRapFirmware
            ? "M566 X%.2lf Y%.2lf Z%.2lf E%.2lf ; sets the jerk limits, mm/min\n"
            : "M205 X%.2lf Y%.2lf Z%.2lf E%.2lf ; sets the jerk limits, mm/sec\n",
            MAX_LIMIT(machine_max_jerk_x) * factor,
            MAX_LIMIT(machine_max_jerk_y) * factor,
            MAX_LIMIT(machine_max_jerk_z) * factor,
            MAX_LIMIT(machine_max_jerk_e) * factor);

        // New Marlin uses M205 J[mm] for junction deviation (only apply if it is > 0)
        file.write_format(writer().set_junction_deviation(MAX_LIMIT(machine_max_junction_deviation)).c_str());

        // Orca: Override input shaping values
        if (print.config().input_shaping_emit.value && flavor != gcfMarlinLegacy) {
            const bool input_shaping_disable = print.config().input_shaping_type.value == InputShaperType::Disable;
            file.write_format(writer().set_input_shaping('X', print.config().input_shaping_damp_x.value,
                print.config().input_shaping_freq_x.value, print.config().opt_serialize("input_shaping_type")).c_str());
            if (flavor != gcfRepRapFirmware && !input_shaping_disable) {
                file.write_format(writer().set_input_shaping('Y', print.config().input_shaping_damp_y.value,
                    print.config().input_shaping_freq_y.value, "").c_str());
            }
        }
    }
#undef MAX_LIMIT
}

// BBS
int GCode::get_bed_temperature(const int extruder_id, const bool is_first_layer, const BedType bed_type) const
{
    std::string bed_temp_key = is_first_layer ? get_bed_temp_1st_layer_key(bed_type) : get_bed_temp_key(bed_type);
    const ConfigOptionInts* bed_temp_opt = m_config.option<ConfigOptionInts>(bed_temp_key);
    return bed_temp_opt->get_at(extruder_id);
}

int GCode::get_highest_bed_temperature(const bool is_first_layer, const Print& print) const
{
    auto bed_type = m_config.curr_bed_type;
    int bed_temp = 0;
    // Only the filaments printed on the first layer touch the bed, so a filament that starts higher up, such as a
    // support interface, must not raise the bed temperature for the rest of the print.
    for (auto fidx : print.get_slice_used_filaments(true)) {
        bed_temp = std::max(bed_temp, get_bed_temperature(fidx, is_first_layer, bed_type));
    }
    return bed_temp;
}

// Write 1st layer bed temperatures into the G-code.
// Only do that if the start G-code does not already contain any M-code controlling an extruder temperature.
// M140 - Set Extruder Temperature
// M190 - Set Extruder Temperature and Wait
void GCode::_print_first_layer_bed_temperature(GCodeOutputStream &file, Print &print, const std::string &gcode, unsigned int first_printing_extruder_id, bool wait)
{
    // Initial bed temperature based on the first extruder.
    // BBS
    std::vector<int> temps_per_bed;
    int bed_temp = 0;
    if (m_config.bed_temperature_formula.value == BedTempFormula::btfHighestTemp) {
        bed_temp = get_highest_bed_temperature(true, print);
    }
    else {
        bed_temp = get_bed_temperature(first_printing_extruder_id, true, print.config().curr_bed_type);
    }
    // Is the bed temperature set by the provided custom G-code?
    int  temp_by_gcode     = -1;
    bool temp_set_by_gcode = custom_gcode_sets_temperature(gcode, 140, 190, false, temp_by_gcode);
    // BBS
#if 0
    if (temp_set_by_gcode && temp_by_gcode >= 0 && temp_by_gcode < 1000)
        temp = temp_by_gcode;
#endif

    // Always call m_writer.set_bed_temperature() so it will set the internal "current" state of the bed temp as if
    // the custom start G-code emited these.
    std::string set_temp_gcode = m_writer.set_bed_temperature(bed_temp, wait);
    if (! temp_set_by_gcode)
        file.write(set_temp_gcode);
}

// Write 1st layer extruder temperatures into the G-code.
// Only do that if the start G-code does not already contain any M-code controlling an extruder temperature.
// M104 - Set Extruder Temperature
// M109 - Set Extruder Temperature and Wait
// RepRapFirmware: G10 Sxx
void GCode::_print_first_layer_extruder_temperatures(GCodeOutputStream &file, Print &print, const std::string &gcode, unsigned int first_printing_extruder_id, bool wait)
{
    // Is the bed temperature set by the provided custom G-code?
    int  temp_by_gcode = -1;
    bool include_g10   = print.config().gcode_flavor == gcfRepRapFirmware;
    if (custom_gcode_sets_temperature(gcode, 104, 109, include_g10, temp_by_gcode)) {
        // Set the extruder temperature at m_writer, but throw away the generated G-code as it will be written with the custom G-code.
        int temp = print.config().nozzle_temperature_initial_layer.get_at(get_filament_config_index((int)first_printing_extruder_id));
        if (temp_by_gcode >= 0 && temp_by_gcode < 1000)
            temp = temp_by_gcode;
        m_writer.set_temperature(temp, wait, first_printing_extruder_id);
    } else {
        // Custom G-code does not set the extruder temperature. Do it now.
        if (print.config().single_extruder_multi_material.value) {
            // Set temperature of the first printing extruder only.
            int temp = print.config().nozzle_temperature_initial_layer.get_at(get_filament_config_index((int)first_printing_extruder_id));
            if (temp > 0)
                file.write(m_writer.set_temperature(temp, wait, first_printing_extruder_id));
        } else {
            // Set temperatures of all the printing extruders.
            for (unsigned int tool_id : print.extruders()) {
                int temp = print.config().nozzle_temperature_initial_layer.get_at(get_filament_config_index((int)tool_id));
                if (m_ooze_prevention.enable && tool_id != first_printing_extruder_id) {
                    if (print.config().idle_temperature.get_at(tool_id) == 0)
                        temp += print.config().standby_temperature_delta.value;
                    else
                        temp = print.config().idle_temperature.get_at(tool_id);
                }
                if (temp > 0)
                    file.write(m_writer.set_temperature(temp, wait, tool_id));
            }
        }
    }
}

inline GCode::ObjectByExtruder& object_by_extruder(
    std::map<unsigned int, std::vector<GCode::ObjectByExtruder>> &by_extruder,
    unsigned int                                                  extruder_id,
    size_t                                                        object_idx,
    size_t                                                        num_objects)
{
    std::vector<GCode::ObjectByExtruder> &objects_by_extruder = by_extruder[extruder_id];
    if (objects_by_extruder.empty())
        objects_by_extruder.assign(num_objects, GCode::ObjectByExtruder());
    return objects_by_extruder[object_idx];
}

inline std::vector<GCode::ObjectByExtruder::Island>& object_islands_by_extruder(
    std::map<unsigned int, std::vector<GCode::ObjectByExtruder>>  &by_extruder,
    unsigned int                                                   extruder_id,
    size_t                                                         object_idx,
    size_t                                                         num_objects,
    size_t                                                         num_islands)
{
    std::vector<GCode::ObjectByExtruder::Island> &islands = object_by_extruder(by_extruder, extruder_id, object_idx, num_objects).islands;
    if (islands.empty())
        islands.assign(num_islands, GCode::ObjectByExtruder::Island());
    return islands;
}

std::vector<GCode::InstanceToPrint> GCode::sort_print_object_instances(
    std::vector<GCode::ObjectByExtruder> 		&objects_by_extruder,
    const std::vector<LayerToPrint> 			&layers,
    // Ordering must be defined for normal (non-sequential print).
    const std::vector<const PrintInstance*> 	*ordering,
    // For sequential print, the instance of the object to be printing has to be defined.
    const size_t                     		 	 single_object_instance_idx)
{
    std::vector<InstanceToPrint> out;

    if (ordering == nullptr) {
        // Sequential print, single object is being printed.
        for (ObjectByExtruder &object_by_extruder : objects_by_extruder) {
            const size_t       layer_id     = &object_by_extruder - objects_by_extruder.data();
            //BBS:add the support of shared print object
            const PrintObject *print_object = layers[layer_id].original_object;
            //const PrintObject *print_object = layers[layer_id].object();
            if (print_object)
                out.emplace_back(object_by_extruder, layer_id, *print_object, single_object_instance_idx, print_object->instances()[single_object_instance_idx].model_instance->get_labeled_id());
        }
    } else {
        // Create mapping from PrintObject* to ObjectByExtruder*.
        std::vector<std::pair<const PrintObject*, ObjectByExtruder*>> sorted;
        sorted.reserve(objects_by_extruder.size());
        for (ObjectByExtruder &object_by_extruder : objects_by_extruder) {
            const size_t       layer_id     = &object_by_extruder - objects_by_extruder.data();
            //BBS:add the support of shared print object
            const PrintObject *print_object = layers[layer_id].original_object;
            //const PrintObject *print_object = layers[layer_id].object();
            if (print_object)
                sorted.emplace_back(print_object, &object_by_extruder);
        }
        std::sort(sorted.begin(), sorted.end());

        if (! sorted.empty()) {
            out.reserve(sorted.size());
            for (const PrintInstance *instance : *ordering) {
                const PrintObject &print_object = *instance->print_object;
                //BBS:add the support of shared print object
                //const PrintObject* print_obj_ptr = &print_object;
                //if (print_object.get_shared_object())
                //    print_obj_ptr = print_object.get_shared_object();
                std::pair<const PrintObject*, ObjectByExtruder*> key(&print_object, nullptr);
                auto it = std::lower_bound(sorted.begin(), sorted.end(), key);
                if (it != sorted.end() && it->first == &print_object)
                    // ObjectByExtruder for this PrintObject was found.
                    out.emplace_back(*it->second, it->second - objects_by_extruder.data(), print_object, instance - print_object.instances().data(), instance->model_instance->get_labeled_id());
            }
        }
    }
    return out;
}

namespace ProcessLayer
{

    static std::string emit_custom_gcode_per_print_z(
        GCode                                                   &gcodegen,
        const CustomGCode::Item 								*custom_gcode,
        unsigned int                                             current_extruder_id,
        // ID of the first extruder printing this layer.
        unsigned int                                             first_extruder_id,
        const PrintConfig                                       &config)
    {
        std::string gcode;
        // BBS
        bool single_filament_print = config.filament_diameter.size() == 1;

        if (custom_gcode != nullptr) {
            // Extruder switches are processed by LayerTools, they should be filtered out.
            assert(custom_gcode->type != CustomGCode::ToolChange);

            CustomGCode::Type   gcode_type = custom_gcode->type;
            bool  				color_change = gcode_type == CustomGCode::ColorChange;
            bool 				tool_change = gcode_type == CustomGCode::ToolChange;
            // Tool Change is applied as Color Change for a single extruder printer only.
            assert(!tool_change || single_filament_print);

            std::string pause_print_msg;
            int m600_extruder_before_layer = -1;
            if (color_change && custom_gcode->extruder > 0)
                m600_extruder_before_layer = custom_gcode->extruder - 1;
            else if (gcode_type == CustomGCode::PausePrint)
                pause_print_msg = custom_gcode->extra;
            //BBS: inserting color gcode is removed
#if 0
            // we should add or not colorprint_change in respect to nozzle_diameter count instead of really used extruders count
            if (color_change || tool_change)
            {
                assert(m600_extruder_before_layer >= 0);
                // Color Change or Tool Change as Color Change.
                // add tag for processor
                gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Color_Change) + ",T" + std::to_string(m600_extruder_before_layer) + "," + custom_gcode->color + "\n";

                if (!single_filament_print && m600_extruder_before_layer >= 0 && first_extruder_id != (unsigned)m600_extruder_before_layer
                    // && !MMU1
                    ) {
                    //! FIXME_in_fw show message during print pause
                    DynamicConfig cfg;
                    cfg.set_key_value("color_change_extruder", new ConfigOptionInt(m600_extruder_before_layer));
                    gcode += gcodegen.placeholder_parser_process("machine_pause_gcode", config.machine_pause_gcode, current_extruder_id, &cfg);
                    gcode += "\n";
                    gcode += "M117 Change filament for Extruder " + std::to_string(m600_extruder_before_layer) + "\n";
                }
                else {
                    gcode += gcodegen.placeholder_parser_process("color_change_gcode", config.color_change_gcode, current_extruder_id);
                    gcode += "\n";
                    //FIXME Tell G-code writer that M600 filled the extruder, thus the G-code writer shall reset the extruder to unretracted state after
                    // return from M600. Thus the G-code generated by the following line is ignored.
                    // see GH issue #6362
                    gcodegen.writer().unretract();
                }
            }
            else {
#endif
                if (gcode_type == CustomGCode::PausePrint) // Pause print
                {
                    // add tag for processor
                    gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Pause_Print, gcodegen.writer().is_bbl_printers()) + "\n";
                    //! FIXME_in_fw show message during print pause
                    //if (!pause_print_msg.empty())
                    //    gcode += "M117 " + pause_print_msg + "\n";
                    gcode += gcodegen.placeholder_parser_process("machine_pause_gcode", config.machine_pause_gcode, current_extruder_id) + "\n";
                }
                else {
                    // add tag for processor
                    gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Custom_Code, gcodegen.writer().is_bbl_printers()) + "\n";
                    if (gcode_type == CustomGCode::Template)    // Template Custom Gcode
                        gcode += gcodegen.placeholder_parser_process("template_custom_gcode", config.template_custom_gcode, current_extruder_id);
                    else                                        // custom Gcode
                        gcode += custom_gcode->extra;

                }
                gcode += "\n";
#if 0
            }
#endif
        }

        return gcode;
    }
} // namespace ProcessLayer

namespace Skirt {
    static void skirt_loops_per_extruder_all_printing(const Print &print, const ExtrusionEntityCollection &skirt, const LayerTools &layer_tools, std::map<unsigned int, std::pair<size_t, size_t>> &skirt_loops_per_extruder_out)
    {
        // Prime all extruders printing over the 1st layer over the skirt lines.
        size_t n_loops = skirt.entities.size();
        size_t n_tools = layer_tools.extruders.size();
        size_t lines_per_extruder = (n_loops + n_tools - 1) / n_tools;

        // BBS. Extrude skirt with first extruder if min_skirt_length is zero
        //ORCA: Always extrude skirt with first extruder, independantly of if the minimum skirt length is zero or not. The code below
        // is left as a placeholder for when a multiextruder support is implemented. Then we will need to extrude the skirt loops for each extruder.
        //const PrintConfig &config = print.config();
        //if (config.min_skirt_length.value < EPSILON) {
            skirt_loops_per_extruder_out[layer_tools.extruders.front()] = std::pair<size_t, size_t>(0, n_loops);
        //} else {
        //    for (size_t i = 0; i < n_loops; i += lines_per_extruder)
        //        skirt_loops_per_extruder_out[layer_tools.extruders[i / lines_per_extruder]] = std::pair<size_t, size_t>(i, std::min(i + lines_per_extruder, n_loops));
        //}
    }

    static std::map<unsigned int, std::pair<size_t, size_t>> make_skirt_loops_per_extruder_1st_layer(
        const Print             				&print,
        const ExtrusionEntityCollection &skirt,
        const LayerTools                		&layer_tools,
        // Heights (print_z) at which the skirt has already been extruded.
        std::vector<coordf_t>  			    	&skirt_done)
    {
        // Extrude skirt at the print_z of the raft layers and normal object layers
        // not at the print_z of the interlaced support material layers.
        std::map<unsigned int, std::pair<size_t, size_t>> skirt_loops_per_extruder_out;
        //For sequential print, the following test may fail when extruding the 2nd and other objects.
        // assert(skirt_done.empty());
        const bool has_skirt_or_draft_shield = print.has_skirt() || print.has_infinite_skirt();
        if (skirt_done.empty() && has_skirt_or_draft_shield && ! skirt.entities.empty() && layer_tools.has_skirt) {
            skirt_loops_per_extruder_all_printing(print, skirt, layer_tools, skirt_loops_per_extruder_out);
            skirt_done.emplace_back(layer_tools.print_z);
        }
        return skirt_loops_per_extruder_out;
    }

    static std::map<unsigned int, std::pair<size_t, size_t>> make_skirt_loops_per_extruder_other_layers(
        const Print 							&print,
        const ExtrusionEntityCollection     &skirt,
        const LayerTools                		&layer_tools,
        // Heights (print_z) at which the skirt has already been extruded.
        std::vector<coordf_t>			    	&skirt_done)
    {
        // Extrude skirt at the print_z of the raft layers and normal object layers
        // not at the print_z of the interlaced support material layers.
        std::map<unsigned int, std::pair<size_t, size_t>> skirt_loops_per_extruder_out;
        const bool has_skirt_or_draft_shield = print.has_skirt() || print.has_infinite_skirt();
        if (has_skirt_or_draft_shield && ! skirt.entities.empty() && layer_tools.has_skirt &&
            // Not enough skirt layers printed yet.
            //FIXME infinite or high skirt does not make sense for sequential print!
            (skirt_done.size() < (size_t)print.config().skirt_height.value || print.has_infinite_skirt())) {
            assert(!skirt_done.empty());
            if (skirt_done.empty())
                return skirt_loops_per_extruder_out;
            // This print_z has not been extruded yet.
            if (skirt_done.back() < layer_tools.print_z - EPSILON) {
#if 0
                // Prime just the first printing extruder. This is original Slic3r's implementation.
                skirt_loops_per_extruder_out[layer_tools.extruders.front()] = std::pair<size_t, size_t>(0, print.config().skirt_loops.value);
#else
                // Prime all extruders planned for this layer, see
                skirt_loops_per_extruder_all_printing(print, skirt, layer_tools, skirt_loops_per_extruder_out);
#endif
                skirt_done.emplace_back(layer_tools.print_z);
            }
        }
        return skirt_loops_per_extruder_out;
    }

    // Multi-diameter mode (after Bambu Studio): the skirt layer height is the Z step since the previous skirt layer,
    // so only a filament whose nozzle can extrude that step may print it. The filament of the previous skirt layer
    // is kept when it qualifies, otherwise every layer would switch to whatever filament happens to open it.
    static std::map<unsigned int, std::pair<size_t, size_t>> make_skirt_loops_multi_diameter(
        const Print                     &print,
        const ExtrusionEntityCollection &skirt,
        const LayerTools                &layer_tools,
        std::vector<coordf_t>           &skirt_done,
        unsigned int                    &last_filament)
    {
        std::map<unsigned int, std::pair<size_t, size_t>> skirt_loops_per_extruder_out;
        const bool has_skirt_or_draft_shield = print.has_skirt() || print.has_infinite_skirt();
        if (! has_skirt_or_draft_shield || skirt.entities.empty() || ! layer_tools.has_skirt || layer_tools.extruders.empty())
            return skirt_loops_per_extruder_out;
        if (skirt_done.size() >= (size_t)print.config().skirt_height.value && ! print.has_infinite_skirt())
            return skirt_loops_per_extruder_out;
        const coordf_t last_z = skirt_done.empty() ? 0. : skirt_done.back();
        if (layer_tools.print_z < last_z + EPSILON)
            return skirt_loops_per_extruder_out;

        const double height         = layer_tools.print_z - last_z;
        unsigned int chosen         = (unsigned int)-1;
        // Tallest among the nozzles the step is too tall for.
        unsigned int tallest        = (unsigned int)-1;
        double       tallest_height = 0.;
        for (unsigned int filament : layer_tools.extruders) {
            const double nozzle = nozzle_diameter_for_filament(print.config(), filament + 1);
            if (nozzle < EPSILON)
                continue;
            const AdaptiveLayerHeightRange range = adaptive_layer_height_range(nozzle);
            if (height < range.min_height - EPSILON)
                continue;
            if (height > range.max_height + EPSILON) {
                if (range.max_height > tallest_height) {
                    tallest_height = range.max_height;
                    tallest        = filament;
                }
                continue;
            }
            if (chosen == (unsigned int)-1 || filament == last_filament)
                chosen = filament;
        }
        if (chosen == (unsigned int)-1) {
            // The step is too thin for every nozzle here: wait for a later layer, the step only grows.
            // Otherwise it is too tall for some of them, and waiting would only widen that gap, so the tallest
            // of those prints it now, clamped to its max height at extrusion time.
            if (tallest == (unsigned int)-1)
                return skirt_loops_per_extruder_out;
            chosen = tallest;
        }

        skirt_loops_per_extruder_out[chosen] = std::pair<size_t, size_t>(0, skirt.entities.size());
        skirt_done.emplace_back(layer_tools.print_z);
        last_filament = chosen;
        return skirt_loops_per_extruder_out;
    }

    static Point find_start_point(ExtrusionLoop& loop, float start_angle) {
        coord_t min_x = std::numeric_limits<coord_t>::max();
        coord_t max_x = std::numeric_limits<coord_t>::min();
        coord_t min_y = min_x;
        coord_t max_y = max_x;

        Points pts;
        loop.collect_points(pts);
        for (Point pt: pts) {
            if (pt.x() < min_x)
                min_x = pt.x();
            else if (pt.x() > max_x)
                max_x = pt.x();
            if (pt.y() < min_y)
                min_y = pt.y();
            else if (pt.y() > max_y)
                max_y = pt.y();
        }

        Point center((min_x + max_x)/2., (min_y + max_y)/2.);
        double r       = center.distance_to(Point(min_x, min_y));
        double deg     = start_angle * PI / 180;
        double shift_x = r * std::cos(deg);
        double shift_y = r * std::sin(deg);
        return Point(center.x()+shift_x, center.y() + shift_y);
    }

} // namespace Skirt

static bool labels_objects_with_m486(GCodeFlavor flavor)
{
    return flavor == gcfMarlinLegacy || flavor == gcfMarlinFirmware || flavor == gcfRepRapFirmware;
}

// Orca: Klipper can't parse object names with spaces and other spetical characters
std::string sanitize_instance_name(const std::string& name) {
    // Replace sequences of non-word characters with an underscore
    static const std::regex non_word_characters("[ !@#$%^&*()=+\\[\\]{};:\",']+");
    std::string result = std::regex_replace(name, non_word_characters, "_");
    // Remove leading and trailing underscores
    if (!result.empty() && result.front() == '_') {
        result.erase(result.begin());
    }
    if (!result.empty() && result.back() == '_') {
        result.erase(result.end() - 1);
    }

    return result;
}

std::string get_instance_name(const PrintObject *object, size_t inst_id) {
    auto obj_name = sanitize_instance_name(object->model_object()->name);
    auto name = obj_name + "_id_" + std::to_string(object->get_id()) + "_copy_" + std::to_string(inst_id);
    return sanitize_instance_name(name);
}

std::pair<std::string, std::string> GCode::exclude_object_labels(const InstanceToPrint &instance)
{
    if (is_BBL_Printer()) {
        const std::string id = std::to_string(instance.label_object_id);
        return { "; start printing object, unique label id: " + id + "\nM624 " + _encode_label_ids_to_base64({ instance.label_object_id }) + "\n",
                 "; stop printing object, unique label id: " + id + "\nM625\n" };
    }
    const PrintInstance &inst   = instance.print_object.instances()[instance.instance_id];
    const GCodeFlavor    flavor = m_print->config().gcode_flavor.value;
    if (flavor == gcfKlipper)
        return { "EXCLUDE_OBJECT_START NAME=" + instance_name(inst) + "\n", "EXCLUDE_OBJECT_END NAME=" + instance_name(inst) + "\n" };
    if (labels_objects_with_m486(flavor))
        return { "M486 S" + std::to_string(inst.unique_id) + "\n", "M486 S-1\n" };
    return {};
}

const std::string& GCode::instance_name(const PrintInstance &instance)
{
    auto [it, inserted] = m_instance_names.try_emplace(&instance);
    if (inserted)
        it->second = get_instance_name(instance.print_object, instance.id);
    return it->second;
}

static void fill_spiral_vase_layer_params(SpiralVaseLayerParams &params, const Print &print, const Layer &layer, bool enabled, float nozzle_diameter)
{
    if (!enabled)
        return;

    const PrintConfig &print_config = print.config();

    if (print_config.spiral_mode) {
        params.smooth_spiral           = print_config.spiral_mode && print_config.spiral_mode_smooth;
        params.max_xy_smoothing        = float(print_config.get_abs_value("spiral_mode_max_xy_smoothing", nozzle_diameter));
        params.starting_flow_ratio     = float(print_config.spiral_starting_flow_ratio);
        params.finishing_flow_ratio    = float(print_config.spiral_finishing_flow_ratio);
        params.filter_short_extrusions = print_config.spiral_mode;
        return;
    }

    for (const LayerRegion *layerm : layer.regions()) {
        if (!layerm->is_spiral_vase_active())
            continue;
        const PrintRegionConfig &region_config = layerm->region().config();
        params.smooth_spiral           = region_config.range_spiral_mode && region_config.range_spiral_mode_smooth;
        params.max_xy_smoothing        = float(region_config.get_abs_value("range_spiral_max_xy_smoothing", nozzle_diameter));
        params.starting_flow_ratio     = float(region_config.range_spiral_starting_flow_ratio);
        params.finishing_flow_ratio    = float(region_config.range_spiral_finishing_flow_ratio);
        params.filter_short_extrusions = region_config.range_spiral_mode;
        return;
    }
}

std::string GCode::generate_skirt(const Print &print,
        const ExtrusionEntityCollection &skirt,
        const Point& offset,
        const float skirt_start_angle,
        const LayerTools &layer_tools,
        const Layer& layer,
        unsigned int extruder_id,
        std::vector<coordf_t> &skirt_done,
        std::pair<coordf_t, unsigned int> &multi_diameter_choice)
{
    
    bool first_layer = layer.is_first_printed_layer();
    std::string gcode;
    // Extrude skirt at the print_z of the raft layers and normal object layers
    // not at the print_z of the interlaced support material layers.
    // Map from extruder ID to <begin, end> index of skirt loops to be extruded with that extruder.
    std::map<unsigned int, std::pair<size_t, size_t>> skirt_loops_per_extruder;
    const bool multi_diameter = print.uses_multiple_nozzle_diameters();
    if (multi_diameter) {
        const size_t group_idx = size_t(&skirt_done - m_skirt_group_done.data());
        assert(group_idx < m_skirt_group_multi_diameter.size());
        MultiDiameterSkirtState &state = m_skirt_group_multi_diameter[group_idx];
        if (std::abs(state.decided_z - layer_tools.print_z) > EPSILON) {
            // An empty decision is taken again: a per-object skirt asks with the filament of each visit.
            state.loops = Skirt::make_skirt_loops_multi_diameter(print, skirt, layer_tools, skirt_done, state.last_filament);
            if (! state.loops.empty())
                state.decided_z = layer_tools.print_z;
        }
        skirt_loops_per_extruder = state.loops;
        // The first skirt layer is the one resting on the bed, wherever the first band top is.
        first_layer = skirt_done.size() == 1;
    } else
    skirt_loops_per_extruder = first_layer ?
        Skirt::make_skirt_loops_per_extruder_1st_layer(print, skirt, layer_tools, skirt_done) :
        Skirt::make_skirt_loops_per_extruder_other_layers(print, skirt, layer_tools, skirt_done);

    if (auto loops_it = skirt_loops_per_extruder.find(extruder_id); loops_it != skirt_loops_per_extruder.end()) {
        const std::pair<size_t, size_t> loops = loops_it->second;
        // Printed: a later visit of this filament on the layer does not print it again.
        if (multi_diameter)
            m_skirt_group_multi_diameter[size_t(&skirt_done - m_skirt_group_done.data())].loops.clear();
       
        set_origin(unscaled(offset));

        m_avoid_crossing_perimeters.use_external_mp();
        float skirt_height = float(skirt_done.back() - (skirt_done.size() == 1 ? 0. : skirt_done[skirt_done.size() - 2]));
        // A step taller than every nozzle on this layer is printed at the nozzle's max height, leaving a gap below.
        if (multi_diameter)
            if (const double nozzle = nozzle_diameter_for_filament(print.config(), extruder_id + 1); nozzle > EPSILON)
                skirt_height = std::min(skirt_height, float(adaptive_layer_height_range(nozzle).max_height));
        Flow layer_skirt_flow = (multi_diameter ? print.skirt_flow(extruder_id + 1) : print.skirt_flow()).with_height(skirt_height);
        double mm3_per_mm = layer_skirt_flow.mm3_per_mm();
        // Decide where to start looping:
        // - If it’s the first layer or if we do NOT want a single-wall skirt/draft shield,
        //   start from loops.first (all loops).
        // - Otherwise, if single_loop_draft_shield == true (and not the first layer),
        //   start from loops.second - 1 (just one loop).
        const size_t start_idx = (first_layer || !print.m_config.single_loop_draft_shield)
                                 ? loops.first
                                 : (loops.second - 1);

        // Loop over the skirt loops and extrude
        for (size_t i = start_idx; i < loops.second; ++i) {
            // Adjust flow according to this layer's layer height.
            ExtrusionLoop loop = *dynamic_cast<const ExtrusionLoop*>(skirt.entities[i]);
            for (ExtrusionPath &path : loop.paths) {
                path.height = layer_skirt_flow.height();
                if (multi_diameter)
                    path.width = layer_skirt_flow.width();
                path.mm3_per_mm = mm3_per_mm;
                // Multi nozzle diameter: the width the line really has on this nozzle.
                if (multi_diameter)
                    path.width = layer_skirt_flow.width();
            }

            // _extrude() prints skirt paths at the support speed.
            if (first_layer && i==loops.first) {
                //set skirt start point location
                const Point desired_start_point = Skirt::find_start_point(loop, skirt_start_angle);
                gcode += this->extrude_loop(loop, "skirt", -1., {}, &desired_start_point);
            }
            else
                gcode += this->extrude_loop(loop, "skirt");

            // If we only want a single wall on non-first layers, break now
            if (!first_layer && print.m_config.single_loop_draft_shield) {
                break;
            }
        }
        m_avoid_crossing_perimeters.use_external_mp(false);
        // Allow a straight travel move to the first object point if this is the first layer (but don't in next layers).
        if (first_layer && loops.first == 0)
            m_avoid_crossing_perimeters.disable_once();
    }
    return gcode;
}

static size_t find_skirt_brim_group_idx(const Print& print, ObjectID object_id, size_t instance_id)
{
    const std::vector<Print::SkirtBrimGroup>& groups = print.skirt_brim_groups();
    for (size_t idx = 0; idx < groups.size(); ++idx) {
        const std::vector<ObjectInstanceID>& instances = groups[idx].instances;
        if (std::any_of(instances.begin(), instances.end(), [object_id, instance_id](const ObjectInstanceID& instance) {
                return instance.object_id == object_id && instance.instance_id == instance_id;
            }))
            return idx;
    }
    return size_t(-1);
}

std::string GCode::generate_object_skirt_group(const Print &print,
        const PrintObject &object,
        size_t instance_id,
        const LayerTools &layer_tools,
        const Layer& layer,
        unsigned int extruder_id)
{
    if (print.config().skirt_type != stPerObject || !layer_tools.has_skirt || print.skirt_brim_groups().empty())
        return {};

    const size_t group_idx = find_skirt_brim_group_idx(print, object.id(), instance_id);
    if (group_idx == size_t(-1) || print.skirt_brim_groups()[group_idx].skirt.empty())
        return {};

    LayerTools object_skirt_tools = layer_tools;
    object_skirt_tools.extruders  = { extruder_id };
    object_skirt_tools.has_skirt  = true;

    return generate_skirt(print, print.skirt_brim_groups()[group_idx].skirt, Point(0, 0), object.config().skirt_start_angle,
                          object_skirt_tools, layer, extruder_id, m_skirt_group_done[group_idx],
                          m_skirt_group_multi_diameter_choice[group_idx]);
}

std::string GCode::generate_object_brim(
    const Print &print,
    const PrintObject &object,
    const size_t instance_id,
    const bool first_layer,
    const unsigned int extruder_id,
    const Layer *object_layer)
{
    // Belt printers lay the brim onto the tilted belt over many layers, so there is
    // nothing special about the first one.  The bands that coincide with an object
    // layer are emitted here; those below the object's first layer are apron and go
    // through process_belt_brim_layer() instead.
    if (object.has_belt_brim()) {
        if (object_layer == nullptr)
            return {};
        const std::vector<ExtrusionEntityCollection> &by_layer = object.belt_brim_by_layer();
        const size_t layer_idx = object_layer->id();
        if (layer_idx >= by_layer.size() || by_layer[layer_idx].empty())
            return {};
        std::string gcode;
        // The band geometry is in the object's local slicing frame, exactly like its
        // perimeters, so it needs this instance's origin.  The caller does not set it
        // until later, and the plate brim path deliberately uses (0, 0) because its
        // geometry is already in plate coordinates.
        m_config.apply(print.default_region_config());
        m_config.apply(object.config(), true);
        // m_layer is not switched to this object until after brim emission, so name
        // the belt-floor owner explicitly or the classification borrows whichever
        // object was visited last.
        BeltFloorObjectGuard floor_owner{ m_belt_floor_object, &object };
        const Point &offset = object.instances()[instance_id].shift;
        this->set_origin(unscale(offset));
        this->on_set_origin(&object, offset);
        m_avoid_crossing_perimeters.use_external_mp();
        for (const ExtrusionEntity *ee : by_layer[layer_idx].entities)
            if (ee != nullptr)
                gcode += this->extrude_entity(*ee, "brim");
        m_avoid_crossing_perimeters.use_external_mp(false);
        m_avoid_crossing_perimeters.disable_once();
        return gcode;
    }

    // Multi-diameter mode (after Bambu Studio): a coarse brim filament extrudes the object's bed band only at the
    // band top, so the brim is laid on that layer by that filament, whose nozzle and merged height the brim flow
    // was generated for.
    const bool multi_diameter_brim = print.uses_multiple_nozzle_diameters() && object.object_brim_filament > 0 &&
                                     object.object_brim_print_z > EPSILON;
    if (multi_diameter_brim) {
        if (object_layer == nullptr || std::abs(object_layer->print_z - object.object_brim_print_z) > EPSILON ||
            extruder_id != (unsigned int)object.object_brim_filament - 1)
            return {};
    } else if (!first_layer)
        return {};

    // A chosen brim filament also waits for its own pass, see process_layer().
    const bool wait_for_owner_filament = multi_diameter_brim || object.config().brim_filament_id.value > 0 ||
        (has_bed_exclude_volumes(m_config) && active_bed_exclude_volume_mode(m_config) != BedExcludeVolumeMode::Shared);
    auto emit_brim = [this, extruder_id, wait_for_owner_filament](const ExtrusionEntityCollection& brim,
                                         const std::vector<ObjectInstanceID>& instances,
                                         const unsigned int brim_filament_id) {
        std::string gcode;
        // Combined brims have an explicit owner filament. Waiting for that
        // filament is only required when each nozzle has different obstacles.
        // Otherwise retain Orca's established first-visit emission order.
        if (wait_for_owner_filament && brim_filament_id != extruder_id)
            return gcode;
        const bool already_emitted = std::none_of(instances.begin(), instances.end(), [this](const ObjectInstanceID& instance) {
            return m_objsWithBrim.find(instance) != m_objsWithBrim.end();
        });
        if (already_emitted || brim.empty())
            return gcode;

        this->set_origin(0., 0.);
        m_avoid_crossing_perimeters.use_external_mp();
        for (const ExtrusionEntity* ee : brim.entities)
            if (ee != nullptr)
                gcode += this->extrude_entity(*ee, "brim");
        m_avoid_crossing_perimeters.use_external_mp(false);
        m_avoid_crossing_perimeters.disable_once();
        for (const ObjectInstanceID& instance : instances)
            m_objsWithBrim.erase(instance);
        return gcode;
    };

    const ObjectInstanceID object_instance_id{ object.id(), instance_id };
    const size_t group_idx = find_skirt_brim_group_idx(print, object.id(), instance_id);
    if (group_idx != size_t(-1)) {
        std::string gcode;
        for (const Print::SkirtBrimGroup::Brim& brim : print.skirt_brim_groups()[group_idx].brims)
            if (std::find(brim.instances.begin(), brim.instances.end(), object_instance_id) != brim.instances.end())
                gcode += emit_brim(brim.brim, brim.instances, brim.filament_id);
        return gcode;
    }

    return {};
}

std::string GCode::process_layer_change_gcode(const Print &print, coordf_t print_z, int most_used_extruder, bool has_wipe_tower)
{
    DynamicConfig config;
    config.set_key_value("most_used_physical_extruder_id", new ConfigOptionInt(m_config.physical_extruder_map.get_at(most_used_extruder)));
    config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
    config.set_key_value("layer_z",   new ConfigOptionFloat(print_z));
    config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
    {
        const int  cur_filament_id = (int) m_writer.filament()->id();
        const auto group_result    = m_print->get_layered_nozzle_group_result();
        config.set_key_value("current_filament_id", new ConfigOptionInt(cur_filament_id));
        config.set_key_value("current_nozzle_id", new ConfigOptionInt(
            nozzle_id_for_gcode_placeholder(group_result, cur_filament_id, (int) m_writer.filament()->extruder_id(), m_layer_index)));
    }

    PrintStatistics curr_print_statistics;
    for (const Extruder &extruder : m_writer.extruders()) {
        double extruded_volume = extruder.extruded_volume() + (has_wipe_tower ? print.wipe_tower_data().used_filament[extruder.id()] * 2.4052f : 0.f); // assumes 1.75mm filament diameter
        double filament_weight = extruded_volume * extruder.filament_density() * 0.001;
        if (filament_weight > 0.)
            curr_print_statistics.total_weight += filament_weight;
    }
    double curr_y_acceleration_limit = -1, curr_accumulated_mass = -1;
    mass_load_limited_machine_acceleration(curr_print_statistics, print, curr_y_acceleration_limit, curr_accumulated_mass);
    // Runs before this layer prints, so the mass added since the last layer change is the previous layer's.
    double previous_layer_mass = curr_print_statistics.total_weight - m_last_layer_accumulated_mass;
    if (previous_layer_mass <= EPSILON) previous_layer_mass = 0.0;
    m_last_layer_accumulated_mass = curr_print_statistics.total_weight;
    config.set_key_value("curr_y_acceleration_limit", new ConfigOptionFloat(curr_y_acceleration_limit));
    config.set_key_value("curr_accumulated_mass", new ConfigOptionFloat(curr_accumulated_mass));
    config.set_key_value("previous_layer_mass", new ConfigOptionFloat(previous_layer_mass));
    // Bambu Studio's name for previous_layer_mass.
    config.set_key_value("curr_layer_mass", new ConfigOptionFloat(previous_layer_mass));

    return this->placeholder_parser_process("layer_change_gcode",
        print.config().layer_change_gcode.value, m_writer.filament()->id(), &config)
        + "\n";
}

// Belt printers: emit one brim-only apron layer.  On a tilted belt the brim ahead
// of the part lands at slicing Z below the object's first layer, because the
// object's layer 0 IS its leading contact with the belt.  Those layers carry brim
// and nothing else.
//
// This is intentionally a short path rather than a variant of process_layer(): an
// apron band has no Layer, and giving it a synthetic one would feed a fabricated
// Layer::id() into initial-layer temperature selection, the spiral vase probe,
// gradual interpolation and cooling.  Correct first-layer treatment comes from
// the height above the belt, which is evaluated per point.
LayerResult GCode::process_belt_brim_layer(
    const Print                     &print,
    const std::vector<LayerToPrint> &layers,
    const LayerTools                &layer_tools,
    const bool                       last_layer,
    const size_t                     single_object_instance_idx,
    const int                        most_used_extruder)
{
    // layer_id 0 is deliberate, not a placeholder.  CoolingBuffer reads it for the
    // initial_layer_fan_speed override and the close_fan_the_first_x_layers gate
    // (CoolingBuffer.cpp), and every apron band is first-layer material by the only
    // definition that means anything on a belt: it lies on the belt plane itself.  Numbering
    // the bands 1, 2, 3... would ramp the fan up while still printing on the belt.
    // spiral_vase_enable false: spiral vase is refused alongside belt brim in
    // Print::validate().  cooling_buffer_flush true: an apron layer is a complete layer, and
    // the default (object_layer || raft_layer || last_layer) is false here, so fan and
    // slowdown would otherwise never be applied to it.
    LayerResult result { {}, 0, false, true };
    if (layer_tools.extruders.empty())
        // Nothing to extrude.
        return result;

    coordf_t print_z = 0.;
    coordf_t height  = 0.;
    for (const LayerToPrint &ltp : layers)
        if (ltp.belt_brim_band != nullptr) {
            print_z = ltp.belt_brim_band->print_z;
            height  = ltp.belt_brim_band->height;
            break;
        }

    // Apron bands precede object layer 0 and have no layer id of their own; they take the
    // filament and nozzle assignment in effect at the first object layer.
    m_cur_layer_idx = 0;

    // Publish the band's Z for _extrude()'s first-layer-plane probe, and make sure
    // it cannot leak past this layer even if an extrusion throws.
    struct BeltBrimZGuard {
        std::optional<coordf_t> &slot;
        ~BeltBrimZGuard() { slot.reset(); }
    } z_guard { m_belt_brim_z };
    m_belt_brim_z = print_z;
    m_layer = nullptr;

    std::string gcode;
    const unsigned int extruder_id = layer_tools.extruders.front();
    if (m_writer.filament() == nullptr || m_writer.filament()->id() != extruder_id)
        gcode += this->set_extruder(extruder_id, print_z);

    // An apron band is a real printed layer: it is counted in m_layer_count, it advances
    // m_layer_index through change_layer(), and the G-code viewer needs its Z/height tags.
    // Keep the same caches and hooks the ordinary path maintains, or the first object layer
    // would compute its height against a stale pre-apron Z and layer-change templates would
    // skip these layers entirely.
    {
        char buf[64];
        gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Layer_Change, m_writer.is_bbl_printers()) + "\n";
        sprintf(buf, ";Z:%g\n", print_z);
        gcode += buf;
        const float band_height = float(height);
        sprintf(buf, ";%s%g\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height, m_writer.is_bbl_printers()).c_str(), band_height);
        gcode += buf;
        m_last_layer_z = float(print_z);
        m_max_layer_z  = std::max(m_max_layer_z, m_last_layer_z);
        m_last_height  = band_height;
    }

    if (! m_config.before_layer_change_gcode.value.empty()) {
        DynamicConfig config;
        config.set_key_value("layer_num",   new ConfigOptionInt(m_layer_index + 1));
        config.set_key_value("layer_z",     new ConfigOptionFloat(print_z));
        config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
        gcode += this->placeholder_parser_process("before_layer_change_gcode",
            print.config().before_layer_change_gcode.value, m_writer.filament()->id(), &config) + "\n";
    }

    gcode += this->change_layer(print_z);

    if (! m_config.layer_change_gcode.value.empty())
        gcode += this->process_layer_change_gcode(print, print_z, most_used_extruder, layer_tools.has_wipe_tower && m_wipe_tower);

    // Objects sharing this apron Z may use different brim filaments; print each in its own tool.
    for (const unsigned int brim_extruder : layer_tools.extruders) {
        if (m_writer.filament() == nullptr || m_writer.filament()->id() != brim_extruder)
            gcode += this->set_extruder(brim_extruder, print_z);
        gcode += this->emit_belt_brim_bands(print, layers, single_object_instance_idx, brim_extruder);
    }

    result.gcode = std::move(gcode);
    return result;
}

// Emit every apron band carried by this set of layers.
//
// Shared by the brim-only branch above and the ordinary process_layer() path.  Both need
// it: an apron band prints below its OWN object's first layer, but on a multi-object belt
// another object can already be printing at that print_z, in which case the layer has an
// object layer, takes the ordinary path, and the band would be silently dropped.
std::string GCode::emit_belt_brim_bands(const Print                     &print,
                                        const std::vector<LayerToPrint> &layers,
                                        const size_t                     single_object_instance_idx,
                                        const unsigned int               extruder_id)
{
    std::string gcode;
    for (const LayerToPrint &ltp : layers) {
        const BeltBrimBand *band = ltp.belt_brim_band;
        if (band == nullptr || band->fills.empty() || ltp.original_object == nullptr)
            continue;
        const PrintObject &object = *ltp.original_object;
        // belt_brim_filament() is 1-based.
        if (! object.has_belt_brim() || static_cast<unsigned int>(object.belt_brim_filament() - 1) != extruder_id)
            continue;
        // Speeds, flow and retraction all read m_config.
        m_config.apply(print.default_region_config());
        m_config.apply(object.config(), true);
        // Apron bands have no Layer at all (m_layer is null here), so the belt
        // floor owner has to be named the same way the object brim names it.
        BeltFloorObjectGuard floor_owner{ m_belt_floor_object, &object };
        const size_t i_begin = single_object_instance_idx == size_t(-1) ? 0 : single_object_instance_idx;
        const size_t i_end   = single_object_instance_idx == size_t(-1) ? object.instances().size()
                                                                       : single_object_instance_idx + 1;
        for (size_t i = i_begin; i < i_end && i < object.instances().size(); ++ i) {
            // Band geometry is object-local, like the object's own extrusions.
            const Point &offset = object.instances()[i].shift;
            this->set_origin(unscale(offset));
            this->on_set_origin(&object, offset);
            m_avoid_crossing_perimeters.use_external_mp();
            for (const ExtrusionEntity *ee : band->fills.entities)
                if (ee != nullptr)
                    gcode += this->extrude_entity(*ee, "brim");
            m_avoid_crossing_perimeters.use_external_mp(false);
            m_avoid_crossing_perimeters.disable_once();
        }
    }
    return gcode;
}

// Bedslinger model. The heavier the bed load, the lower the achievable Y acceleration for a given
// drive force (a = F / (bed_mass + printed_mass)). Reads machine_max_force_Y / machine_bed_mass_Y (both
// default 0, i.e. absent on every existing printer), in which case it just returns the min configured Y
// acceleration.
void GCode::mass_load_limited_machine_acceleration(
    const PrintStatistics &curr_print_statistics,
    const Print           &print,             // input
    double                &y_acceleration_limit_res,  // output
    double                &accumulated_mass_res)
{
    double curr_acceleration_y_config = 1e10;
    auto  &machine_max_acceleration_y = print.config().machine_max_acceleration_y.values;
    for (auto &temp : machine_max_acceleration_y)
        if (curr_acceleration_y_config > temp) curr_acceleration_y_config = temp;
    accumulated_mass_res = curr_print_statistics.total_weight;
    // mass in g, acceleration in mm/s2
    double machine_max_force_Y = print.config().machine_max_force_Y.getFloat(),
        machine_bed_mass_Y = print.config().machine_bed_mass_Y.getFloat();
    if (machine_max_force_Y > EPSILON && machine_bed_mass_Y > EPSILON) {
        // This item is not applicable to this printer  FIXME-other printers need acceleration limit?
        double virtual_force_g_mms2 = machine_max_force_Y * 1e6,  // x N =x * 1e6 g*mm/s2
            curr_acceleration_temp  = curr_acceleration_y_config; // temps
        if (accumulated_mass_res > EPSILON) {
            curr_acceleration_temp = virtual_force_g_mms2 / (machine_bed_mass_Y + accumulated_mass_res);
            y_acceleration_limit_res = std::min(curr_acceleration_temp, curr_acceleration_y_config);
        } else {
            y_acceleration_limit_res = curr_acceleration_y_config;
            BOOST_LOG_TRIVIAL(info) << "mass_load_limited_machine_acceleration: Printed mass not detected";
        }
    } else {
        y_acceleration_limit_res = curr_acceleration_y_config;
    }
}

// Farthest-point timelapse. Scan every extrusion path on this layer and record the point
// farthest from the camera (bed origin 0,0), plus which extruder prints it and whether that extruder is
// the photo head (most_used_extruder). Called only when the subsystem is enabled, so it is a no-op for
// every printer that does not set farthest_point_timelapse.
// Orca: the PrintRegionConfig filament keys are named outer_wall_filament_id / sparse_infill_filament_id /
// internal_solid_filament_id (handle_legacy renames), so the region reads use those names.
void GCode::compute_farthest_point(const std::vector<LayerToPrint> &layers, int most_used_extruder,
                                   const std::map<std::pair<const SupportLayer *, ExtrusionRole>, unsigned int> &support_filaments)
{
    m_farthest_point_timelapse.farthest_point = Point(0, 0);
    m_farthest_point_timelapse.farthest_gcode_pos = Vec2d(0, 0);
    m_farthest_point_timelapse.farthest_extruder_id = 0;
    m_farthest_point_timelapse.farthest_is_photo_head = false;

    // Track farthest point for external perimeters and fallback (infill/support) separately
    int64_t max_dist_sq_ext = -1;
    Point   farthest_point_ext;
    int     farthest_extruder_ext = 0;

    int64_t max_dist_sq_fallback = -1;
    Point   farthest_point_fallback;
    int     farthest_extruder_fallback = 0;

    // Recursive visitor: call fn(const ExtrusionPath&) for every leaf path
    auto for_each_path = [](const ExtrusionEntity *entity, const auto &fn, const auto &self) -> void {
        if (entity->is_collection()) {
            for (const auto *child : static_cast<const ExtrusionEntityCollection *>(entity)->entities)
                self(child, fn, self);
        } else if (entity->is_loop()) {
            for (const ExtrusionPath &p : static_cast<const ExtrusionLoop *>(entity)->paths)
                fn(p);
        } else if (const auto *mp = dynamic_cast<const ExtrusionMultiPath *>(entity)) {
            for (const ExtrusionPath &p : mp->paths)
                fn(p);
        } else {
            fn(static_cast<const ExtrusionPath &>(*entity));
        }
    };

    auto is_ext_perimeter_role = [](ExtrusionRole role) -> bool {
        return role == erExternalPerimeter;
    };
    auto is_fallback_role = [](ExtrusionRole role) -> bool {
        return role == erInternalInfill || role == erSolidInfill || role == erTopSolidInfill;
    };
    auto is_candidate_support_role = [](ExtrusionRole role) -> bool {
        return role == erSupportMaterial || role == erSupportMaterialInterface || role == erSupportTransition;
    };

    // Update a (max_dist_sq, point, extruder_id) triple
    auto update_max = [](int64_t &max_dsq, Point &out_point, int &out_ext,
                         const Point &p, const Point &shift, int extruder_id) {
        Point global = p + shift;
        int64_t dsq = (int64_t)global.x() * global.x() + (int64_t)global.y() * global.y();
        if (dsq > max_dsq) {
            max_dsq = dsq;
            out_point = global;
            out_ext = extruder_id;
        }
    };

    // Collect candidate endpoints from one ExtrusionPath, handling arc fitting.
    // Orca: ExtrusionPath::polyline is a Polyline3 (Point3 points) rather than a 2D Polyline, so each
    // stored point is projected to 2D via to_point() before the distance test (Z is irrelevant here).
    auto collect_from_path = [&update_max](int64_t &max_dsq, Point &out_point, int &out_ext,
                                           const ExtrusionPath &path, const Point &shift, int extruder_id) {
        const Polyline3 &poly = path.polyline;
        if (poly.points.empty()) return;

        if (!poly.fitting_result.empty()) {
            if (poly.fitting_result.front().start_point_index < poly.points.size())
                update_max(max_dsq, out_point, out_ext,
                           poly.points[poly.fitting_result.front().start_point_index].to_point(), shift, extruder_id);

            for (const PathFittingData &seg : poly.fitting_result) {
                if (seg.path_type == EMovePathType::Linear_move) {
                    for (size_t i = seg.start_point_index; i <= seg.end_point_index && i < poly.points.size(); ++i)
                        update_max(max_dsq, out_point, out_ext, poly.points[i].to_point(), shift, extruder_id);
                } else if (seg.path_type == EMovePathType::Arc_move_cw || seg.path_type == EMovePathType::Arc_move_ccw) {
                    update_max(max_dsq, out_point, out_ext, seg.arc_data.end_point, shift, extruder_id);
                }
            }
        } else {
            for (const Point3 &pt : poly.points)
                update_max(max_dsq, out_point, out_ext, pt.to_point(), shift, extruder_id);
        }
    };

    // Single pass: scan all paths, collecting ext-perimeter and fallback candidates.
    // Use original_object (not ltp.object()) to get instance shifts, because
    // ltp.object() may return a shared/merged PrintObject whose instances() only
    // reflects one copy's shift. original_object preserves the per-ModelObject
    // PrintObject with correct instance positions.
    for (const LayerToPrint &ltp : layers) {
        const PrintObject *print_obj = ltp.original_object;
        if (!print_obj) continue;

        for (const PrintInstance &inst : print_obj->instances()) {
            const Point &shift = inst.shift;

            if (ltp.object_layer) {
                for (const LayerRegion *region : ltp.object_layer->regions()) {
                    const PrintRegionConfig &rcfg = region->region().config();

                    for (const ExtrusionEntity *entity : region->perimeters.entities) {
                        for_each_path(entity, [&](const ExtrusionPath &path) {
                            if (is_ext_perimeter_role(path.role()))
                                collect_from_path(max_dist_sq_ext, farthest_point_ext, farthest_extruder_ext,
                                                  path, shift, (int)get_extruder_id(rcfg.outer_wall_filament_id.value - 1));
                        }, for_each_path);
                    }

                    for (const ExtrusionEntity *entity : region->fills.entities) {
                        for_each_path(entity, [&](const ExtrusionPath &path) {
                            if (!is_fallback_role(path.role())) return;
                            int eid = (path.role() == erInternalInfill)
                                ? (int)get_extruder_id(rcfg.sparse_infill_filament_id.value - 1)
                                : (int)get_extruder_id(rcfg.internal_solid_filament_id.value - 1);
                            collect_from_path(max_dist_sq_fallback, farthest_point_fallback, farthest_extruder_fallback,
                                              path, shift, eid);
                        }, for_each_path);
                    }
                }
            }

            if (ltp.support_layer) {
                for (const ExtrusionEntity *entity : ltp.support_layer->support_fills.entities) {
                    for_each_path(entity, [&](const ExtrusionPath &path) {
                        if (!is_candidate_support_role(path.role())) return;
                        auto support_filament = support_filaments.find({ ltp.support_layer, path.role() });
                        if (support_filament == support_filaments.end()) return;
                        int eid = (int)get_extruder_id(support_filament->second);
                        collect_from_path(max_dist_sq_fallback, farthest_point_fallback, farthest_extruder_fallback,
                                          path, shift, eid);
                    }, for_each_path);
                }
            }
        }
    }

    // Prefer external perimeter result; fall back to infill/support
    int64_t max_dist_sq;
    if (max_dist_sq_ext > 0) {
        max_dist_sq = max_dist_sq_ext;
        m_farthest_point_timelapse.farthest_point = farthest_point_ext;
        m_farthest_point_timelapse.farthest_extruder_id = farthest_extruder_ext;
    } else {
        max_dist_sq = max_dist_sq_fallback;
        m_farthest_point_timelapse.farthest_point = farthest_point_fallback;
        m_farthest_point_timelapse.farthest_extruder_id = farthest_extruder_fallback;
    }

    if (max_dist_sq > 0) {
        m_farthest_point_timelapse.farthest_gcode_pos = unscale(m_farthest_point_timelapse.farthest_point);
        // Single nozzle with AMS: all virtual extruders share one physical nozzle,
        // so the nozzle is always the photo head regardless of which filament is used.
        bool single_nozzle = (m_config.nozzle_diameter.size() <= 1);
        m_farthest_point_timelapse.farthest_is_photo_head = single_nozzle || (m_farthest_point_timelapse.farthest_extruder_id == most_used_extruder);
    }
}

// Build the per-layer timelapse snapshot g-code. Extracted from the former process_layer
// `insert_timelapse_gcode` lambda so the per-extrusion inline hook in _extrude() can call it too.
// Byte-identical to the old lambda whenever the farthest-point subsystem is off (skip_pos_pick=false +
// m_farthest_point_timelapse.enabled=false → farthest_point unset in the picker ctx and
// farthest_point_timelapse_enabled=false in the template).
// Orca: returns the g-code string directly (Orca's timelapse path never tracked a final_pos travel
// optimization).
std::string GCode::generate_timelapse_gcode(const Print &print, coordf_t print_z, int most_used_extruder,
                                            const std::set<size_t> *layer_object_label_ids,
                                            const std::vector<const PrintObject*> *printed_objects,
                                            bool skip_pos_pick)
{
    if (!m_writer.filament())
        return {};

    std::string timelapse_gcode;
    if (!print.config().time_lapse_gcode.value.empty()) {
        const DynamicConfig config = timelapse_gcode_config(print, print_z, most_used_extruder, printed_objects, skip_pos_pick);
        timelapse_gcode = this->placeholder_parser_process("time_lapse_gcode", print.config().time_lapse_gcode.value, m_writer.filament()->id(), &config) + "\n";
    }

    if (!timelapse_gcode.empty()) {
        // Rack printers, as Bambu Studio: the inline photo triggers the shutter where the head already is, so the
        // tracked position stays valid. Clearing it would turn the next spiral lift into an XY travel followed by
        // a lift and a descent at the target.
        if (!(skip_pos_pick && m_config.handle_hotend_as_extruder.value))
            m_writer.set_current_position_clear(false);

        double temp_z_after_tool_change;
        if (GCodeProcessor::get_last_z_from_gcode(timelapse_gcode, temp_z_after_tool_change)) {
            Vec3d pos = m_writer.get_position();
            pos(2)    = temp_z_after_tool_change;
            m_writer.set_position(pos);
        }
    }

    // (layer_object_label_ids->size() < 64) this restriction comes from _encode_label_ids_to_base64()
    if (layer_object_label_ids &&
        is_BBL_Printer() &&
        (print.num_object_instances() <= g_max_label_object) && // Don't support too many objects on one plate
        (print.num_object_instances() > 1) &&                 // Don't support skipping single object
        (!layer_object_label_ids->empty()) &&
        (print.calib_params().mode == CalibMode::Calib_None)) {
        std::ostringstream oss;
        for (auto it = layer_object_label_ids->begin(); it != layer_object_label_ids->end(); ++it) {
            if (it != layer_object_label_ids->begin()) oss << ",";
            oss << *it;
        }

        std::string start_str = std::string("; object ids of layer ") + std::to_string(m_layer_index + 1) + (" start: ") + oss.str() + "\n";
        start_str += "M624 " + _encode_label_ids_to_base64(std::vector<size_t>(layer_object_label_ids->begin(), layer_object_label_ids->end())) + "\n";

        std::string end_str = std::string("; object ids of this layer") + std::to_string(m_layer_index + 1) + (" end: ") + oss.str() + "\n";
        end_str   += "M625\n";

        timelapse_gcode = start_str + timelapse_gcode + end_str;
    }

    return timelapse_gcode;
}

DynamicConfig GCode::timelapse_gcode_config(const Print &print, coordf_t print_z, int most_used_extruder,
                                            const std::vector<const PrintObject*> *printed_objects,
                                            bool skip_pos_pick)
{
    assert(m_writer.filament());
    PosPickCtx ctx;
    ctx.curr_pos = { (coord_t)(scale_(m_writer.get_position().x())),(coord_t)(scale_(m_writer.get_position().y())) };
    ctx.curr_layer = this->layer();
    ctx.curr_extruder_id = m_writer.filament()->extruder_id();
    ctx.picture_extruder_id = most_used_extruder;
    if (m_farthest_point_timelapse.enabled) {
        // farthest_point is stored in the global print frame (includes plate origin); the picker works in
        // the plate-relative frame, so subtract the plate origin here.
        Vec3d po = print.get_plate_origin();
        ctx.farthest_point = m_farthest_point_timelapse.farthest_point - Point(scale_(po.x()), scale_(po.y()));
    }
    if (m_config.print_sequence == PrintSequence::ByObject && printed_objects)
        ctx.printed_objects = *printed_objects;

    auto timelapse_pos = (skip_pos_pick || !m_timelapse_uses_pos) ? DefaultTimelapsePos : m_timelapse_pos_picker.pick_pos(ctx);

    DynamicConfig config;
    config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
    config.set_key_value("layer_z", new ConfigOptionFloat(print_z));
    config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
    config.set_key_value("most_used_physical_extruder_id", new ConfigOptionInt(m_config.physical_extruder_map.get_at(most_used_extruder)));
    config.set_key_value("curr_physical_extruder_id", new ConfigOptionInt(m_config.physical_extruder_map.get_at(ctx.curr_extruder_id)));
    config.set_key_value("timelapse_pos_x", new ConfigOptionInt((int)timelapse_pos.x()));
    config.set_key_value("timelapse_pos_y", new ConfigOptionInt((int)timelapse_pos.y()));
    config.set_key_value("has_timelapse_safe_pos", new ConfigOptionBool(timelapse_pos != DefaultTimelapsePos));
    config.set_key_value("timelapse_inline_photo", new ConfigOptionBool(skip_pos_pick));
    config.set_key_value("farthest_point_timelapse_enabled", new ConfigOptionBool(m_farthest_point_timelapse.enabled));
    config.set_key_value("clear_to_x0", new ConfigOptionBool(m_timelapse_uses_clear_to_x0 && m_timelapse_pos_picker.get_is_clear_to_x0(ctx)));
    return config;
}

// In sequential mode, process_layer is called once per each object and its copy,
// therefore layers will contain a single entry and single_object_instance_idx will point to the copy of the object.
// In non-sequential mode, process_layer is called per each print_z height with all object and support layers accumulated.
// For multi-material prints, this routine minimizes extruder switches by gathering extruder specific extrusion paths
// and performing the extruder specific extrusions together.

LayerResult GCode::process_layer(
    const Print                    			&print,
    // Set of object & print layers of the same PrintObject and with the same print_z.
    const std::vector<LayerToPrint> 		&layers,
    const LayerTools        		        &layer_tools,
    const bool                               last_layer,
    // Pairs of PrintObject index and its instance index.
    const std::vector<const PrintInstance*> *ordering,
    const int                               most_used_extruder,
    // If set to size_t(-1), then print all copies of all objects.
    // Otherwise print a single copy of a single object.
    const size_t                     		 single_object_instance_idx,
    // BBS
    const bool                               prime_extruder)
{
    assert(! layers.empty());
    // Either printing all copies of all objects, or just a single copy of a single object.
    assert(single_object_instance_idx == size_t(-1) || layers.size() == 1);

    // First object, support and raft layer, if available.
    const Layer         *object_layer  = nullptr;
    const SupportLayer  *support_layer = nullptr;
    const SupportLayer  *raft_layer    = nullptr;
    for (const LayerToPrint &l : layers) {
        if (l.object_layer && ! object_layer)
            object_layer = l.object_layer;
        if (l.support_layer) {
            if (! support_layer)
                support_layer = l.support_layer;
            if (! raft_layer && support_layer->id() < support_layer->object()->slicing_parameters().raft_layers())
                raft_layer = support_layer;
        }
    }

    // Belt printers: a brim-only apron layer has neither an object nor a support
    // layer, so it must be handled before layer_ptr is dereferenced below.
    if (object_layer == nullptr && support_layer == nullptr &&
        std::any_of(layers.begin(), layers.end(),
                    [](const LayerToPrint &l) { return l.belt_brim_band != nullptr; }))
        return this->process_belt_brim_layer(print, layers, layer_tools, last_layer, single_object_instance_idx, most_used_extruder);

    const Layer* layer_ptr = nullptr;
    if (object_layer != nullptr)
        layer_ptr = object_layer;
    else if (support_layer != nullptr)
        layer_ptr = support_layer;
    const Layer& layer = *layer_ptr;
    m_cur_layer_idx = layer.id();
    // A per-layer nozzle grouping can move the active filament to another variant column on a
    // layer boundary without a toolchange, so re-resolve the writer's config column here.
    if (Extruder *cur_filament = m_writer.filament())
        cur_filament->set_config_index((int)get_filament_config_index((int)cur_filament->id()));
    LayerResult   result { {}, layer.id(), false, last_layer };
    if (layer_tools.extruders.empty())
        // Nothing to extrude.
        return result;

    // Extract 1st object_layer and support_layer of this set of layers with an equal print_z.
    coordf_t             print_z       = layer.print_z;
    //BBS: using layer id to judge whether the layer is first layer is wrong. Because if the normal
    //support is attached above the object, and support layers has independent layer height, then the lowest support
    //interface layer id is 0.
    bool                 first_layer   = (layer.id() == 0 && abs(layer.bottom_z()) < EPSILON);
    // Multi-diameter: the layers up to the top of the highest bed-contact band print first layer extrusions.
    const bool           first_layer_phase = first_layer || (m_multi_diameter_first_band_z > 0. && print_z <= m_multi_diameter_first_band_z + EPSILON);
    m_writer.set_is_first_layer(first_layer_phase);
    // Multi nozzle diameter: each object's bed band reaches its first printed layer at its own print_z, so its
    // brim goes down there (see Layer::is_first_printed_layer()). Otherwise the brim layer is the first layer.
    const bool multi_diameter = print.uses_multiple_nozzle_diameters();
    auto is_object_brim_layer = [multi_diameter, first_layer](const Layer *object_layer) {
        return multi_diameter ? object_layer != nullptr && object_layer->is_first_printed_layer() : first_layer;
    };
    unsigned int         first_extruder_id = layer_tools.extruders.front();
    // The filaments the layer is printed with one after the other. Those changed to inside the layer take over what the first one prints.
    const std::vector<unsigned int> layer_extruders(layer_tools.extruders.begin(), layer_tools.in_layer_extruders.empty() ?
        layer_tools.extruders.end() : layer_tools.extruders.begin() + 1);
    m_in_layer = { layer_tools.in_layer_codes.empty() ? nullptr : &layer_tools };

    // Initialize config with the 1st object to be printed at this layer.
    m_config.apply(layer.object()->config(), true);

    // Check whether it is possible to apply the spiral vase logic for this layer.
    // Just a reminder: A spiral vase mode is allowed for a single object, single material print only.
    m_enable_loop_clipping = true;
    m_spiral_vase_layer      = false;
    if (m_spiral_vase && layers.size() == 1 && support_layer == nullptr && layer_tools.in_layer_codes.empty()) {
        bool enable = (layer.id() > 0 || !print.has_brim()) && (layer.id() >= (size_t)print.config().skirt_height.value && ! print.has_infinite_skirt());
        if (enable) {
            const bool global_spiral = print.config().spiral_mode;
            bool       has_spiral_region = false;
            for (const LayerRegion *layer_region : layer.regions()) {
                if (layer_region->perimeters.items_count() > 1u ||
                    layer_region->fills.items_count() > 0) {
                    enable = false;
                    break;
                }
                if (layer_region->is_spiral_vase_active())
                    has_spiral_region = true;
            }
            if (!global_spiral && !has_spiral_region)
                enable = false;
            if (enable && global_spiral) {
                for (const LayerRegion *layer_region : layer.regions())
                    if (size_t(layer_region->region().config().bottom_shell_layers.value) > layer.id()) {
                        enable = false;
                        break;
                    }
            }
            if (enable) {
                const Layer *upper = layer.upper_layer;
                bool         next_spiral = false;
                if (upper != nullptr) {
                    for (const LayerRegion *lr : upper->regions())
                        if (lr->is_spiral_vase_active()) {
                            next_spiral = true;
                            break;
                        }
                }
                result.spiral_vase_zone_last = upper == nullptr || !next_spiral;
            }
        }
        result.spiral_vase_enable = enable;
        m_spiral_vase_layer       = enable;
        // The smoothing distance can be a percentage of the diameter of the nozzle that prints the vase.
        fill_spiral_vase_layer_params(result.spiral_params, print, layer, enable, enable ? float(EXTRUDER_CONFIG(nozzle_diameter)) : 0.f);
        // If we're going to apply spiralvase to this layer, disable loop clipping.
        m_enable_loop_clipping = !enable;
    }
    if (!m_spiral_vase_layer || print.config().spiral_mode)
        m_range_spiral_vase_loop_end_valid = false;

    std::string gcode;
    assert(is_decimal_separator_point()); // for the sprintfs

    // add tag for processor
    gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Layer_Change, m_writer.is_bbl_printers()) + "\n";
    // export layer z
    char buf[80];
    sprintf(buf, print.is_BBL_printer() ? "; Z_HEIGHT: %g\n" : ";Z:%g\n", print_z);
    gcode += buf;
    // export layer height
    float height = first_layer ? static_cast<float>(print_z) : static_cast<float>(print_z) - m_last_layer_z;
    sprintf(buf, ";%s%g\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height, m_writer.is_bbl_printers()).c_str(), height);
    gcode += buf;
    // update caches
    m_last_layer_z = static_cast<float>(print_z);
    m_max_layer_z  = std::max(m_max_layer_z, m_last_layer_z);
    m_last_height = height;

    // Set new layer - this will change Z and force a retraction if retract_when_changing_layer is enabled.
    if (! m_config.before_layer_change_gcode.value.empty()) {
        DynamicConfig config;
        config.set_key_value("layer_num",   new ConfigOptionInt(m_layer_index + 1));
        config.set_key_value("layer_z",     new ConfigOptionFloat(print_z));
        config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
        gcode += this->placeholder_parser_process("before_layer_change_gcode",
            print.config().before_layer_change_gcode.value, m_writer.filament()->id(), &config)
            + "\n";
    }

    PrinterStructure printer_structure           = m_config.printer_structure.value;
    bool is_i3_printer = printer_structure == PrinterStructure::psI3;
    bool is_multi_extruder = m_config.nozzle_diameter.size() > 1;

    // Farthest-point timelapse enable-fold. Corexy-only: gated OFF for i3 (psI3 → A1/A2L), for
    // smooth timelapse, and whenever the toggle is unset. When false every downstream hook (compute,
    // _extrude inline photo, process_layer case gates, template ternary) is inert, so the whole shipping
    // fleet that does not set farthest_point_timelapse is byte-identical to the pre-existing behavior.
    m_farthest_point_timelapse.enabled = m_config.farthest_point_timelapse.value
        && m_config.timelapse_type.value == TimelapseType::tlTraditional
        && printer_structure != PrinterStructure::psI3;
    m_farthest_point_timelapse.most_used_extruder = most_used_extruder;
    m_farthest_point_timelapse.inserted_this_layer = false;

    bool need_insert_timelapse_gcode_for_traditional = false;
    if ((!m_wipe_tower || !m_wipe_tower->enable_timelapse_print()) && (is_BBL_Printer() || !m_config.time_lapse_gcode.value.empty())) {
        need_insert_timelapse_gcode_for_traditional = ((is_i3_printer && !m_spiral_vase) || is_multi_extruder);
    }

    bool has_insert_timelapse_gcode = false;
    bool has_wipe_tower             = (layer_tools.has_wipe_tower && m_wipe_tower);


    const LiftType auto_lift_type = lift_type_in_place(ZHopType(FILAMENT_CONFIG(z_hop_types)));

    // BBS: don't use lazy_raise when enable spiral vase
    gcode += this->change_layer(print_z);  // this will increase m_layer_index
    update_layer_related_config(m_layer_index);
    update_placeholder_parser_with_variant_params();
    // Per-height-range vase: keep XY at the previous loop split point so the next
    // perimeter does not travel from a timelapse/layer-change park position.
    if (m_spiral_vase_layer && !print.config().spiral_mode && m_range_spiral_vase_loop_end_valid) {
        m_need_change_layer_lift_z = false;
        this->set_last_pos(m_range_spiral_vase_loop_end);
        m_writer.set_position(Vec3d(unscale<double>(m_range_spiral_vase_loop_end.x()),
                                      unscale<double>(m_range_spiral_vase_loop_end.y()),
                                      m_nominal_z));
    }
    m_layer = &layer;
    m_object_layer_over_raft = false;

    if (!need_insert_timelapse_gcode_for_traditional && !m_config.time_lapse_gcode.value.empty() && !is_BBL_Printer()) {
        const DynamicConfig config = timelapse_gcode_config(print, print_z, most_used_extruder, &m_printed_objects, false);
        gcode += this->placeholder_parser_process("time_lapse_gcode",
             print.config().time_lapse_gcode.value, m_writer.filament()->id(), &config)
             + "\n";
    }

    if (!m_config.layer_change_gcode.value.empty())
        gcode += this->process_layer_change_gcode(print, print_z, most_used_extruder, has_wipe_tower);

    // Belt printers: ordinary-layer apron bands (a band whose print_z coincides with an
    // object/support layer, so it takes this path rather than the brim-only branch) are
    // NOT emitted here anymore.  They used to be laid down with whatever tool happened to
    // be active; instead they are now emitted inside the extruder loop below, in their
    // own brim-filament pass and before that pass's object extrusion, so the brim goes
    // down first with the correct tool.  See the emit_belt_brim_for_extruder call.

    //Calibration Layer-specific GCode
    // ORCA-Belt: on belt printers the calibration object is counter-rotated to
    // stand upright in slicing space on top of a support wedge, so its first
    // layer starts above Z=0 (at its position along the belt) with support-only
    // layers below it. Reference the per-height calibration bands to the bottom
    // of the object so they keep their designed meaning; on regular printers
    // the object base is at Z=0 and calib_z == print_z.
    double calib_z = print_z;
    if (m_config.belt_printer.value && print.calib_mode() != CalibMode::Calib_None) {
        // Skip empty ghost layers the grid may produce below the object.
        for (const Layer* l : layer.object()->layers())
            if (!l->lslices.empty()) {
                calib_z = print_z - (l->print_z - l->height);
                break;
            }
    }
    switch (print.calib_mode()) {
        case CalibMode::Calib_PA_Tower: {
            gcode += writer().set_pressure_advance(this->interpolate_value_across_layers(static_cast<float>(print.calib_params().start),
                                                                                         static_cast<float>(print.calib_params().end),
                                                                                         static_cast<float>(print.calib_params().step)));
            break;
        }
        case CalibMode::Calib_Temp_Tower: {
            // Name the tool printing the tower: on a multi-tool printer a bare M104 goes to
            // whichever tool the firmware considers active.
            const int tool = m_writer.filament() ? static_cast<int>(m_writer.filament()->id()) : -1;
            // ORCA-Belt: the sectioned variant prints each temperature as its
            // own object in native belt orientation, with the temperature
            // encoded in the object name ("temp_230") — step per object
            // instead of ramping per layer band.
            int sectioned_temp = 0;
            if (m_config.belt_printer.value &&
                sscanf(layer.object()->model_object()->name.c_str(), "temp_%d", &sectioned_temp) == 1 &&
                sectioned_temp > 0) {
                gcode += writer().set_temperature(static_cast<unsigned int>(sectioned_temp), false, tool);
            } else {
                gcode += writer().set_temperature(this->interpolate_value_across_layers(static_cast<float>(print.calib_params().start), static_cast<float>(print.calib_params().end), 5.0f), false, tool);
            }
            break;
        }
        case CalibMode::Calib_VFA_Tower: {
            // Step the outer wall speed from start to end across the tower's layers. The VFA calibration sizes the
            // geometry so each speed step spans one visual block (a fixed number of layers), so the layer-based
            // stepping stays aligned with the blocks regardless of nozzle size / layer height.
            float _speed = this->interpolate_value_across_layers(static_cast<float>(print.calib_params().start),
                                                                 static_cast<float>(print.calib_params().end),
                                                                 static_cast<float>(print.calib_params().step));
            m_calib_config.set_key_value("outer_wall_speed", new ConfigOptionFloatsNullable({std::round(_speed)}));
            break;
        }
        case CalibMode::Calib_Vol_speed_Tower: {
            auto _speed = print.calib_params().start + std::max(0.0, calib_z) * print.calib_params().step;
            m_calib_config.set_key_value("outer_wall_speed", new ConfigOptionFloatsNullable({std::round(_speed)}));
            break;
        }
        case CalibMode::Calib_Retraction_tower: {
            auto _length = print.calib_params().start + std::floor(std::max(0.0,calib_z-0.4)) * print.calib_params().step;
            DynamicConfig _cfg;
            _cfg.set_key_value("retraction_length", new ConfigOptionFloats{_length});
            writer().config.apply(_cfg);
            sprintf(buf, "; Calib_Retraction_tower: Z_HEIGHT: %g, length:%g\n", calib_z, _length);
            gcode += buf;
            break;
        }
        case CalibMode::Calib_Input_shaping_freq: {
            if (m_layer_index == 1){
                gcode += writer().set_input_shaping('A', print.calib_params().start, 0.f, print.calib_params().shaper_type);
            } else {
                if (print.calib_params().freqStartX == print.calib_params().freqStartY && print.calib_params().freqEndX == print.calib_params().freqEndY) {
                    gcode += writer().set_input_shaping('A', 0.f, this->interpolate_value_across_layers(print.calib_params().freqStartX, print.calib_params().freqEndX), "");
                } else {
                    gcode += writer().set_input_shaping('X', 0.f, this->interpolate_value_across_layers(print.calib_params().freqStartX, print.calib_params().freqEndX), "");
                    gcode += writer().set_input_shaping('Y', 0.f, this->interpolate_value_across_layers(print.calib_params().freqStartY, print.calib_params().freqEndY), "");
                }
            }
            break;
        }
        case CalibMode::Calib_Input_shaping_damp: {
            if (m_layer_index == 1){
                gcode += writer().set_input_shaping('X', 0.f, print.calib_params().freqStartX, print.calib_params().shaper_type);
                gcode += writer().set_input_shaping('Y', 0.f, print.calib_params().freqStartY, print.calib_params().shaper_type);
            } else {
                gcode += writer().set_input_shaping('A', this->interpolate_value_across_layers(print.calib_params().start, print.calib_params().end), 0.f, "");
            }
            break;
        }
        case CalibMode::Calib_Cornering: {
            if (m_writer.get_gcode_flavor() == gcfMarlinFirmware &&
                !m_config.machine_max_junction_deviation.values.empty() &&
                m_config.machine_max_junction_deviation.values.front() > 0) {
                gcode += writer().set_junction_deviation(this->interpolate_value_across_layers(print.calib_params().start, print.calib_params().end));
            } else {
                gcode += writer().set_jerk_xy(this->interpolate_value_across_layers(print.calib_params().start, print.calib_params().end));
            }
            break;
        }
    }

    //BBS
    if (first_layer_phase) {
        // Orca: we don't need to optimize the Klipper as only set once
        if (NOZZLE_CONFIG(default_acceleration) > 0 && NOZZLE_CONFIG(initial_layer_acceleration) > 0) {
            gcode += m_writer.set_print_acceleration((unsigned int)floor(NOZZLE_CONFIG(initial_layer_acceleration) + 0.5));
        }

        if (NOZZLE_CONFIG(default_jerk) > 0 && NOZZLE_CONFIG(initial_layer_jerk) > 0) {
            gcode += m_writer.set_jerk_xy(NOZZLE_CONFIG(initial_layer_jerk));
        }

        if (m_writer.get_gcode_flavor() == gcfMarlinFirmware && NOZZLE_CONFIG(default_junction_deviation) > 0) {
            gcode += m_writer.set_junction_deviation(NOZZLE_CONFIG(default_junction_deviation));
        }
    }

    // Belt printers: defer the temperature/PLR transition until the entire layer
    // is past the first-layer band above the belt.  Elsewhere (non-belt printers,
    // support-only layers) the legacy `!first_layer` predicate applies, so
    // behavior is bit-identical to the pre-feature path.
    bool past_first_layer_band = !first_layer;
    if (int past = this->belt_layer_past_first_layer_band(object_layer); past >= 0)
        past_first_layer_band = past > 0;
    // Multi-diameter: a merged first band reaches the bed but is extruded above the first grid layer. Keep the
    // first layer temperatures until every bed-contact band is printed.
    if (m_multi_diameter_first_band_z > 0.)
        past_first_layer_band = print_z > m_multi_diameter_first_band_z + EPSILON;

    if (past_first_layer_band && !m_second_layer_things_done) {
        // Orca: set power loss recovery
        const auto plr_mode = print.config().enable_power_loss_recovery.value;
        gcode += m_writer.enable_power_loss_recovery(plr_mode);

        if (print.is_BBL_printer()) {
            // BBS: open first layer inspection at second layer
            if (print.config().scan_first_layer.value) {
                // BBS: retract first to avoid droping when scan model
                gcode += this->retract();
                gcode += "M976 S1 P1 ; scan model before printing 2nd layer\n";
                gcode += "M400 P100\n";
                gcode += this->unretract();
            }
        }
      // Reset acceleration at sencond layer
      // Orca: only set once, don't need to call set_accel_and_jerk
      if (NOZZLE_CONFIG(default_acceleration) > 0 && NOZZLE_CONFIG(initial_layer_acceleration) > 0) {
        gcode += m_writer.set_print_acceleration((unsigned int) floor(NOZZLE_CONFIG(default_acceleration) + 0.5));
      }

      if (NOZZLE_CONFIG(default_jerk) > 0 && NOZZLE_CONFIG(initial_layer_jerk) > 0) {
        gcode += m_writer.set_jerk_xy(NOZZLE_CONFIG(default_jerk));
      }

        // Transition from 1st to 2nd layer: set non-initial-layer nozzle temperatures.
        // IMEX parallel modes: secondary carriages (T1-T3) never receive tool-change commands,
        // so they're not in m_writer.extruders() and multiple_extruders==false (max id==0).
        // Use the static set_temperature path for IMEX so the T index is always emitted.
        // In primary mode, fall through to the standard path — tool changes handle temps normally.
        if (!m_imex_parallel_mode.empty() && m_imex_parallel_mode != kImexPrimaryMode) {
            // All active tools need explicit temps — none receive tool-change commands,
            // so we can't rely on the condition used for non-IMEX (temp != initial_layer_temp).
            // A tool whose initial and regular temps are the same still needs to be set here.
            // Mutually exclusive with the `else` below, so a head skipped here gets no
            // transition at all. `tool_idx` is physical; the printing head uses this layer's
            // own filament, the parallel carriages resolve through the head map.
            // nozzle_temperature is indexed by column: bound in slot space, or an out-of-slot
            // logical reaches get_filament_config_index and comes back as filament 0.
            // filament_diameter is the slot-space yardstick -- one entry per filament slot,
            // never variant-expanded -- and is the bound the pressure advance loop uses too.
            const int num_filament_slots = (int) print.config().filament_diameter.values.size();
            // Bounds-checked, not get_at() -- see IMEXHelpers.hpp. A clamp would hand the
            // "initial" branch below to whichever secondary sits on pem[0], giving it the wrong
            // filament's transition temperature and never its own.
            const int initial_physical =
                ((int) first_extruder_id >= 0 &&
                 (int) first_extruder_id < (int) m_config.physical_extruder_map.values.size())
                    ? m_config.physical_extruder_map.values[(int) first_extruder_id]
                    : -1;
            for (int tool_idx : get_imex_active_tools(print)) {
                const int logical = (tool_idx == initial_physical)
                    ? (int)first_extruder_id
                    : resolve_filament_for_head(
                          m_imex_head_filament_map, m_config.physical_extruder_map, tool_idx);
                if (logical < 0 || logical >= num_filament_slots) continue;
                // Variant-expanded printers column each filament; index as the `else` does.
                int temperature = print.config().nozzle_temperature.get_at(get_filament_config_index(logical));
                if (temperature > 0)
                    gcode += GCodeWriter::set_temperature(temperature, m_writer.config.gcode_flavor, false,
                        tool_idx, "set IMEX tool temperature");
            }
        } else {
            // Adjust nozzle temperatures as prescribed by the nozzle dependent
            // nozzle_temperature_initial_layer vs. temperature settings.
            // Multi-diameter mode sets them per filament below.
            if (! print.uses_multiple_nozzle_diameters())
            for (const Extruder& extruder : m_writer.extruders()) {
                if ((print.config().single_extruder_multi_material.value || m_ooze_prevention.enable) &&
                    extruder.id() != m_writer.filament()->id())
                    // In single extruder multi material mode, set the temperature for the current extruder only.
                    continue;
                size_t fi = get_filament_config_index((int)extruder.id());
                int temperature = print.config().nozzle_temperature.get_at(fi);
                if (temperature > 0 && temperature != print.config().nozzle_temperature_initial_layer.get_at(fi))
                    gcode += m_writer.set_temperature(temperature, false, extruder.id());
            }
        }

        // BBS
        int bed_temp = 0;
        if (m_config.bed_temperature_formula == BedTempFormula::btfHighestTemp)
            bed_temp = get_highest_bed_temperature(false,print);
        else
            bed_temp = get_bed_temperature(first_extruder_id, false, m_config.curr_bed_type);
        gcode += m_writer.set_bed_temperature(bed_temp);
        // Mark the temperature transition from 1st to 2nd layer to be finished.
        m_second_layer_things_done = true;
    }

    // Multi-diameter mode (after Bambu Studio 2.9.2): a merged bed-contact band may end above the second grid
    // layer. Each filament leaves its first layer temperature once, after its own bed-contact bands are printed.
    if (print.uses_multiple_nozzle_diameters() && ! first_layer) {
        for (const Extruder &extruder : m_writer.extruders()) {
            if ((print.config().single_extruder_multi_material.value || m_ooze_prevention.enable) &&
                extruder.id() != m_writer.filament()->id())
                continue;
            if (m_nozzle_temp_transition_done.count(extruder.id()) != 0 || this->filament_in_first_layer_phase(extruder.id()))
                continue;
            m_nozzle_temp_transition_done.insert(extruder.id());
            const size_t fi          = get_filament_config_index((int) extruder.id());
            const int    temperature = print.config().nozzle_temperature.get_at(fi);
            if (temperature > 0 && temperature != print.config().nozzle_temperature_initial_layer.get_at(fi))
                gcode += m_writer.set_temperature(temperature, false, extruder.id());
        }
    }

    if (single_object_instance_idx == size_t(-1)) {
        // Normal (non-sequential) print.
        gcode += ProcessLayer::emit_custom_gcode_per_print_z(*this, layer_tools.custom_gcode, m_writer.filament()->id(), first_extruder_id, print.config());
    }

    // BBS: get next extruder according to flush and soluble
    auto get_next_extruder = [&](int current_extruder,const std::vector<unsigned int>&extruders) {
        std::vector<float> flush_matrix(cast<float>(get_flush_volumes_matrix(m_config.flush_volumes_matrix.values, 0, m_config.nozzle_diameter.values.size())));
        const unsigned int number_of_extruders = (unsigned int)(sqrt(flush_matrix.size()) + EPSILON);
        // Extract purging volumes for each extruder pair:
        std::vector<std::vector<float>> wipe_volumes;
        for (unsigned int i = 0; i < number_of_extruders; ++i)
            wipe_volumes.push_back(std::vector<float>(flush_matrix.begin() + i * number_of_extruders, flush_matrix.begin() + (i + 1) * number_of_extruders));
        unsigned int next_extruder = current_extruder;
        float min_flush = std::numeric_limits<float>::max();
        for (auto extruder_id : extruders) {
            if (print.config().filament_soluble.get_at(extruder_id) || extruder_id == current_extruder)
                continue;
            if (wipe_volumes[current_extruder][extruder_id] < min_flush) {
                next_extruder = extruder_id;
                min_flush = wipe_volumes[current_extruder][extruder_id];
            }
        }
        return next_extruder;
    };
    
    const bool overhang_fan = overhang_fan_enabled(m_config, m_enable_cooling_markers);
    if (m_config.gcode_overhangs)
        m_infill_overhang_estimator.forget_infill_footprints();
    for (const auto &layer_to_print : layers) {
        if (layer_to_print.object_layer && prepares_overhang_estimator(*layer_to_print.object_layer, overhang_fan))
            m_extrusion_quality_estimator.prepare_for_new_layer(layer_to_print.original_object, layer_to_print.object_layer);
        if (m_config.gcode_overhangs && layer_to_print.object_layer != nullptr) {
            const PrecomputedOverhangLayer *precomputed =
                m_extrusion_quality_estimator.precomputed_layer(layer_to_print.original_object, layer_to_print.object_layer);
            m_wall_overhang_estimator.prepare_for_lower_layer(layer_to_print.original_object, layer_to_print.object_layer,
                precomputed != nullptr ? precomputed->lower_boundaries : nullptr,
                precomputed != nullptr ? precomputed->boundaries : nullptr);
            if (precomputed != nullptr && precomputed->lower_infill_footprint)
                m_infill_overhang_estimator.prepare_for_infill_layer(layer_to_print.original_object, layer_to_print.object_layer->lower_layer,
                    precomputed->lower_infill_footprint);
        }
    }

    // Group extrusions by an extruder, then by an object, an island and a region.
    std::map<unsigned int, std::vector<ObjectByExtruder>> by_extruder;
    // Farthest-point timelapse: per-support-layer/role → extruder map, consumed only by
    // compute_farthest_point (below, gated on m_farthest_point_timelapse.enabled). Populated alongside the
    // existing support-extruder assignment; unused (and thus output-neutral) when the subsystem is off.
    std::map<std::pair<const SupportLayer *, ExtrusionRole>, unsigned int> support_filaments;
    std::vector<std::unique_ptr<ExtrusionEntityCollection>> split_perimeter_storage;
    bool is_anything_overridden = const_cast<LayerTools&>(layer_tools).wiping_extrusions().is_anything_overridden();
    for (const LayerToPrint &layer_to_print : layers) {
        if (layer_to_print.support_layer != nullptr) {
            const SupportLayer &support_layer = *layer_to_print.support_layer;
            const PrintObject& object = *layer_to_print.original_object;
            if (! support_layer.support_fills.entities.empty()) {
                ExtrusionRole   role               = support_layer.support_fills.role();
                bool            has_support        = role == erMixed || role == erSupportMaterial || role == erSupportTransition;
                bool            has_interface      = role == erMixed || role == erSupportMaterialInterface;
                // Extruder ID of the support base. -1 if "don't care".
                unsigned int    support_extruder   = object.config().support_filament.value - 1;
                // Shall the support be printed with the active extruder, preferably with non-soluble, to avoid tool changes?
                bool            support_dontcare   = object.config().support_filament.value == 0;
                // Extruder ID of the support interface. -1 if "don't care".
                unsigned int    interface_extruder = object.config().support_interface_filament.value - 1;
                // Shall the support interface be printed with the active extruder, preferably with non-soluble, to avoid tool changes?
                bool            interface_dontcare = object.config().support_interface_filament.value == 0;

                // Multi nozzle diameter: a merged slab is printed by the filament the support merge plan reserved for it.
                if (support_dontcare && support_layer.planned_filament_id > 0) {
                    support_extruder = (unsigned int) (support_layer.planned_filament_id - 1);
                    support_dontcare = false;
                }
                if (interface_dontcare && support_layer.planned_interface_filament_id > 0) {
                    interface_extruder = (unsigned int) (support_layer.planned_interface_filament_id - 1);
                    interface_dontcare = false;
                }

                // BBS: apply wiping overridden extruders
                WipingExtrusions& wiping_extrusions = const_cast<LayerTools&>(layer_tools).wiping_extrusions();
                if (support_dontcare) {
                    int extruder_override = wiping_extrusions.get_support_extruder_overrides(&object);
                    if (extruder_override >= 0) {
                        support_extruder = extruder_override;
                        support_dontcare = false;
                    }
                }

                if (interface_dontcare) {
                    int extruder_override = wiping_extrusions.get_support_interface_extruder_overrides(&object);
                    if (extruder_override >= 0) {
                        interface_extruder = extruder_override;
                        interface_dontcare = false;
                    }
                }

                // BBS: try to print support base with a filament other than interface filament
                if (support_dontcare && !interface_dontcare) {
                    unsigned int dontcare_extruder = first_extruder_id;
                    for (unsigned int extruder_id : layer_extruders) {
                        if (print.config().filament_soluble.get_at(extruder_id))
                            continue;

                        //BBS: now we don't consider interface filament used in other object
                        if (extruder_id == interface_extruder)
                            continue;

                        dontcare_extruder = extruder_id;
                        break;
                    }
                #if 0
                    //BBS: not found a suitable extruder in current layer ,dontcare_extruider==first_extruder_id==interface_extruder
                    if (dontcare_extruder == interface_extruder && (object.config().support_interface_not_for_body && object.config().support_interface_filament.value!=0)) {
                        // BBS : get a suitable extruder from other layer
                        auto all_extruders = print.extruders();
                        dontcare_extruder = get_next_extruder(dontcare_extruder, all_extruders);
                    }
                #endif

                    if (support_dontcare)
                        support_extruder = dontcare_extruder;
                }
                else if (support_dontcare || interface_dontcare) {
                    // Some support will be printed with "don't care" material, preferably non-soluble.
                    // Is the current extruder assigned a soluble filament?
                    unsigned int dontcare_extruder = first_extruder_id;
                    if (print.config().filament_soluble.get_at(dontcare_extruder)) {
                        // The last extruder printed on the previous layer extrudes soluble filament.
                        // Try to find a non-soluble extruder on the same layer.
                        for (unsigned int extruder_id : layer_extruders)
                            if (! print.config().filament_soluble.get_at(extruder_id)) {
                                dontcare_extruder = extruder_id;
                                break;
                            }
                    }
                    if (print.config().filament_is_support.get_at(dontcare_extruder)) {
                        // The last extruder printed on the previous layer extrudes support filament.
                        // Try to find a non-support extruder on the same layer.
                        for (unsigned int extruder_id : layer_extruders)
                            if (!print.config().filament_is_support.get_at(extruder_id)) {
                                dontcare_extruder = extruder_id;
                                break;
                            }
                    }
                    if (support_dontcare)
                        support_extruder = dontcare_extruder;
                    if (interface_dontcare)
                        interface_extruder = dontcare_extruder;
                }
                // Both the support and the support interface are printed with the same extruder, therefore
                // the interface may be interleaved with the support base.
                bool single_extruder = ! has_support || support_extruder == interface_extruder;
                // Farthest-point timelapse: record the extruder for each support role so
                // compute_farthest_point can attribute farthest support points correctly.
                if (has_support) {
                    support_filaments[{ &support_layer, erSupportMaterial }] = support_extruder;
                    support_filaments[{ &support_layer, erSupportTransition }] = support_extruder;
                }
                if (has_interface) {
                    support_filaments[{ &support_layer, erSupportMaterialInterface }] =
                        single_extruder ? (has_support ? support_extruder : interface_extruder) : interface_extruder;
                }
                // Assign an extruder to the base.
                ObjectByExtruder &obj = object_by_extruder(by_extruder, has_support ? support_extruder : interface_extruder, &layer_to_print - layers.data(), layers.size());
                obj.support = &support_layer.support_fills;
                obj.support_extrusion_role = single_extruder ? erMixed : erSupportMaterial;
                if (! single_extruder && has_interface) {
                    ObjectByExtruder &obj_interface = object_by_extruder(by_extruder, interface_extruder, &layer_to_print - layers.data(), layers.size());
                    obj_interface.support = &support_layer.support_fills;
                    obj_interface.support_extrusion_role = erSupportMaterialInterface;
                }
            }
        }

        if (layer_to_print.object_layer != nullptr) {
            const Layer &layer = *layer_to_print.object_layer;
            // We now define a strategy for building perimeters and fills. The separation
            // between regions doesn't matter in terms of printing order, as we follow
            // another logic instead:
            // - we group all extrusions by extruder so that we minimize toolchanges
            // - we start from the last used extruder
            // - for each extruder, we group extrusions by island
            // - for each island, we extrude perimeters first, unless user set the infill_first
            //   option
            // (Still, we have to keep track of regions because we need to apply their config)
            size_t n_slices = layer.lslices.size();
            const std::vector<BoundingBox> &layer_surface_bboxes = layer.lslices_bboxes;
            // Traverse the slices in an increasing order of bounding box size, so that the islands inside another islands are tested first,
            // so we can just test a point inside ExPolygon::contour and we may skip testing the holes.
            std::vector<size_t> slices_test_order;
            slices_test_order.reserve(n_slices);
            for (size_t i = 0; i < n_slices; ++ i)
                slices_test_order.emplace_back(i);
            std::sort(slices_test_order.begin(), slices_test_order.end(), [&layer_surface_bboxes](size_t i, size_t j) {
                const Vec2d s1 = layer_surface_bboxes[i].size().cast<double>();
                const Vec2d s2 = layer_surface_bboxes[j].size().cast<double>();
                return s1.x() * s1.y() < s2.x() * s2.y();
            });
            auto point_inside_surface = [&layer, &layer_surface_bboxes](const size_t i, const Point &point) {
                const BoundingBox &bbox = layer_surface_bboxes[i];
                return point(0) >= bbox.min(0) && point(0) < bbox.max(0) &&
                       point(1) >= bbox.min(1) && point(1) < bbox.max(1) &&
                       layer.lslices[i].contour.contains(point);
            };

            for (size_t region_id = 0; region_id < layer.regions().size(); ++ region_id) {
                const LayerRegion *layerm = layer.regions()[region_id];
                if (layerm == nullptr)
                    continue;
                // PrintObjects own the PrintRegions, thus the pointer to PrintRegion would be unique to a PrintObject, they would not
                // identify the content of PrintRegion accross the whole print uniquely. Translate to a Print specific PrintRegion.
                const PrintRegion &region = print.get_print_region(layerm->region().print_region_id());

                // Now we must process perimeters and infills and create islands of extrusions in by_region std::map.
                // It is also necessary to save which extrusions are part of MM wiping and which are not.
                // The process is almost the same for perimeters and infills - we will do it in a cycle that repeats twice:
                std::vector<unsigned int> printing_extruders;
                for (const ObjectByExtruder::Island::Region::Type entity_type : { ObjectByExtruder::Island::Region::INFILL, ObjectByExtruder::Island::Region::PERIMETERS }) {
                    for (const ExtrusionEntity *ee : (entity_type == ObjectByExtruder::Island::Region::INFILL) ? layerm->fills.entities : layerm->perimeters.entities) {
                        // extrusions represents infill or perimeter extrusions of a single island.
                        assert(dynamic_cast<const ExtrusionEntityCollection*>(ee) != nullptr);
                        const auto *extrusions = static_cast<const ExtrusionEntityCollection*>(ee);
                        if (extrusions->entities.empty()) // This shouldn't happen but first_point() would fail.
                            continue;

                        auto process_extrusions = [&](const ExtrusionEntityCollection *current_extrusions,
                                                       const ExtrusionEntityCollection *overrides_key,
                                                       bool                             use_overrides) {
                            // This extrusion is part of certain Region, which tells us which extruder should be used for it.
                            int correct_extruder_id = layer_tools.extruder(*current_extrusions, region);

                            const WipingExtrusions::ExtruderPerCopy *entity_overrides = nullptr;
                            if (! layer_tools.has_extruder(correct_extruder_id)) {
                                // A mixed-color slot is absent from layer_tools.extruders by design:
                                // resolve_mixed_filaments() replaced it with its physical components,
                                // and the sublayer block emits its geometry separately. Reassigning it
                                // to the last extruder here would print it in the wrong colour, so only
                                // fall back for genuinely stale (dontcare) extruders.
                                if (!layer_tools.is_mixed_slot(correct_extruder_id)) {
                                    // this entity is not overridden, but its extruder is not in layer_tools - we'll print it
                                    // by last extruder on this layer (could happen e.g. when a wiping object is taller than others - dontcare extruders are eradicated from layer_tools)
                                    correct_extruder_id = layer_extruders.back();
                                }
                            }
                            printing_extruders.clear();
                            if (is_anything_overridden && use_overrides) {
                                entity_overrides = const_cast<LayerTools&>(layer_tools).wiping_extrusions().get_extruder_overrides(overrides_key, layer_to_print.original_object, correct_extruder_id, layer_to_print.object()->instances().size());
                                if (entity_overrides == nullptr) {
                                    printing_extruders.emplace_back(correct_extruder_id);
                                } else {
                                    printing_extruders.reserve(entity_overrides->size());
                                    for (int extruder : *entity_overrides)
                                        printing_extruders.emplace_back(extruder >= 0 ?
                                            // at least one copy is overridden to use this extruder
                                            extruder :
                                            // at least one copy would normally be printed with this extruder (see get_extruder_overrides function for explanation)
                                            static_cast<unsigned int>(- extruder - 1));
                                    Slic3r::sort_remove_duplicates(printing_extruders);
                                }
                            } else {
                                printing_extruders.emplace_back(correct_extruder_id);
                            }

                            // Now we must add this extrusion into the by_extruder map, once for each extruder that will print it.
                            for (unsigned int extruder : printing_extruders) {
                                std::vector<ObjectByExtruder::Island> &islands = object_islands_by_extruder(
                                    by_extruder,
                                    extruder,
                                    &layer_to_print - layers.data(),
                                    layers.size(), n_slices + 1);
                                for (size_t i = 0; i <= n_slices; ++i) {
                                    bool   last       = i == n_slices;
                                    size_t island_idx = last ? n_slices : slices_test_order[i];
                                    if (last || point_inside_surface(island_idx, current_extrusions->first_point())) {
                                        if (islands[island_idx].by_region.empty())
                                            islands[island_idx].by_region.assign(print.num_print_regions(), ObjectByExtruder::Island::Region());
                                        islands[island_idx].by_region[region.print_region_id()].append(entity_type, current_extrusions, entity_overrides);
                                        break;
                                    }
                                }
                            }
                        };

                        const auto is_inner = [](const ExtrusionEntity *entity) { return is_inner_wall(*entity); };
                        const size_t inner_count = entity_type == ObjectByExtruder::Island::Region::PERIMETERS ?
                            std::count_if(extrusions->entities.begin(), extrusions->entities.end(), is_inner) : 0;
                        bool split_mixed_perimeters =
                            region.config().outer_wall_filament_id.value != region.config().inner_wall_filament_id.value &&
                            inner_count > 0 && inner_count < extrusions->entities.size();

                        if (split_mixed_perimeters) {
                            auto outer_perimeters = std::make_unique<ExtrusionEntityCollection>();
                            auto inner_perimeters = std::make_unique<ExtrusionEntityCollection>();
                            for (const ExtrusionEntity *entity : extrusions->entities)
                                (is_inner(entity) ? inner_perimeters : outer_perimeters)->append(*entity);

                            split_perimeter_storage.emplace_back(std::move(outer_perimeters));
                            process_extrusions(split_perimeter_storage.back().get(), nullptr, false);
                            split_perimeter_storage.emplace_back(std::move(inner_perimeters));
                            process_extrusions(split_perimeter_storage.back().get(), nullptr, false);
                        } else {
                            process_extrusions(extrusions, extrusions, true);
                        }
                    }
                }
            } // for regions
        }
    } // for objects

    // Farthest-point timelapse: once all this layer's extrusions are grouped, find the point
    // farthest from the camera. No-op when the subsystem is disabled.
    if (m_farthest_point_timelapse.enabled)
        compute_farthest_point(layers, most_used_extruder, support_filaments);

    // Per filament: instances to print, and the visit sequence over them. Island-level ordering
    // may visit an instance more than once per layer; otherwise one visit per instance.
    std::map<unsigned int, std::pair<std::vector<InstanceToPrint>, std::vector<InstanceVisit>>> filament_to_print_instances;
    {
        // Order individual islands rather than whole instances. Off for by-object sequencing,
        // sequential printing, and the explicit AsObjectList order, which tour whole instances.
        const bool island_level_ordering = print.config().print_sequence != PrintSequence::ByObject &&
            single_object_instance_idx == size_t(-1) &&
            print.config().print_order != PrintOrder::AsObjectList;
        // A mixed-color slot is absent from layer_tools.extruders by design: resolve_mixed_filaments()
        // replaced it with its physical components. Its geometry is still keyed under the slot in
        // by_extruder though, and the sublayer emitter looks the plan up by slot id, so append the
        // slots here. Appending rather than merging leaves the flush-optimized order untouched.
        std::vector<unsigned int> plan_filaments = layer_extruders;
        for (const auto &grp : layer_tools.mixed_sub_layer_groups)
            if (std::find(plan_filaments.begin(), plan_filaments.end(), grp.mixed_slot_0based) == plan_filaments.end())
                plan_filaments.push_back(grp.mixed_slot_0based);

        for (unsigned int filament_id : plan_filaments) {
            auto objects_by_extruder_it = by_extruder.find(filament_id);
            if (objects_by_extruder_it == by_extruder.end()) continue;

            auto &filament_plan = filament_to_print_instances[filament_id];

            if (!island_level_ordering) {
                // One visit per instance, printing all of its islands.
                filament_plan.first = sort_print_object_instances(objects_by_extruder_it->second, layers, ordering, single_object_instance_idx);
                filament_plan.second.reserve(filament_plan.first.size());
                for (size_t i = 0; i < filament_plan.first.size(); ++i)
                    filament_plan.second.push_back({i, {}, true});
                continue;
            }

            int   plate_idx = print.get_plate_index();
            Point wt_pos(print.config().wipe_tower_x.get_at(plate_idx), print.config().wipe_tower_y.get_at(plate_idx));

            // Build the instances and one tour node per non-empty island (a single node for
            // instances without chainable islands). Positions quantized to 1 mm so small
            // centroid drift between layers still hits the tour cache below.
            std::vector<GCode::ObjectByExtruder> &objects_by_extruder = objects_by_extruder_it->second;
            std::vector<InstanceToPrint> &instances = filament_plan.first;
            std::vector<IslandOrderNode> nodes;
            std::vector<std::pair<size_t, bool>> layout;   // Per instance, see IslandOrderCacheEntry
            std::vector<size_t>          node_instances;
            auto quantize_to_mm = [](const Point &pt) -> Point {
                const coord_t grid = coord_t(scale_(1.));
                // Round to the nearest 1 mm symmetrically (integer division truncates toward
                // zero, which would make the bucket straddling the origin twice as wide).
                auto q = [grid](coord_t v) -> coord_t {
                    return ((v >= 0 ? v + grid / 2 : v - grid / 2) / grid) * grid;
                };
                return Point(q(pt.x()), q(pt.y()));
            };
            for (ObjectByExtruder &object_by_extruder : objects_by_extruder) {
                if (object_by_extruder.islands.empty() && (object_by_extruder.support == nullptr || object_by_extruder.support->empty())) continue;

                const size_t       layer_id     = &object_by_extruder - objects_by_extruder.data();
                const PrintObject *print_object = layers[layer_id].original_object;
                if (print_object == nullptr)
                    continue;
                const Layer *obj_layer = layers[layer_id].object_layer;
                std::vector<ObjectByExtruder::Island> &islands = object_by_extruder.islands;
                const bool islands_chainable = obj_layer != nullptr && islands.size() == obj_layer->lslices.size() + 1;
                for (size_t instance_id = 0; instance_id < print_object->instances().size(); ++instance_id) {
                    const size_t instance_idx = instances.size();
                    instances.emplace_back(object_by_extruder, layer_id, *print_object, instance_id,
                                           print_object->instances()[instance_id].model_instance->get_labeled_id());
                    layout.emplace_back(islands.size(), ! islands.empty() && ! islands.back().by_region.empty());
                    const Point &shift = print_object->instances()[instance_id].shift;
                    const size_t first_node = nodes.size();
                    if (islands_chainable)
                        for (size_t i = 0; i + 1 < islands.size(); ++i)
                            if (!islands[i].by_region.empty()) {
                                nodes.push_back({print_object->id(), instance_id, i,
                                                 quantize_to_mm(obj_layer->lslices[i].contour.centroid() + shift)});
                                node_instances.emplace_back(instance_idx);
                            }
                    if (nodes.size() == first_node) {
                        // No chainable islands: tour the whole instance as one stop.
                        nodes.push_back({print_object->id(), instance_id, size_t(-1), quantize_to_mm(shift)});
                        node_instances.emplace_back(instance_idx);
                    }
                }
            }

            // Reuse the cached tour while this filament's island layout is unchanged.
            auto &cache_entry = m_ordering_cache[filament_id];
            if (! (cache_entry.nodes == nodes && cache_entry.layout == layout)) {
                cache_entry.nodes  = nodes;
                cache_entry.layout = layout;
                Points node_points;
                node_points.reserve(nodes.size());
                for (const IslandOrderNode &node : nodes)
                    node_points.emplace_back(node.pos);
                std::vector<size_t> tour = order_points_with_strategy(node_points, print.config().print_order, &wt_pos);
                // Chained starting near the wipe tower, reversed so the layer ends near it.
                std::reverse(tour.begin(), tour.end());

                // Group consecutive tour stops of the same instance into visits.
                std::vector<InstanceVisit> visits;
                std::vector<bool> instance_seen(instances.size(), false);
                std::vector<int>  last_visit_of_instance(instances.size(), -1);
                for (size_t node_idx : tour) {
                    const size_t instance_idx = node_instances[node_idx];
                    if (visits.empty() || visits.back().instance_idx != instance_idx) {
                        visits.push_back({instance_idx, {}, !instance_seen[instance_idx]});
                        instance_seen[instance_idx] = true;
                    }
                    if (nodes[node_idx].island_idx != size_t(-1))
                        visits.back().islands.emplace_back(nodes[node_idx].island_idx);
                    last_visit_of_instance[instance_idx] = int(visits.size()) - 1;
                }
                // The trailing catch-all island has no geometry to chain by; append it to the
                // instance's last visit.
                for (size_t i = 0; i < instances.size(); ++i) {
                    if (last_visit_of_instance[i] < 0)
                        continue;
                    InstanceVisit &last_visit = visits[size_t(last_visit_of_instance[i])];
                    if (last_visit.islands.empty())
                        // A visit without explicit islands already prints everything.
                        continue;
                    std::vector<ObjectByExtruder::Island> &islands = instances[i].object_by_extruder.islands;
                    if (! islands.empty() && ! islands.back().by_region.empty())
                        last_visit.islands.emplace_back(islands.size() - 1);
                }
                cache_entry.visits = std::move(visits);
            }
            filament_plan.second = cache_entry.visits;
        }
    }

    std::set<size_t> layer_object_label_ids;
    for (auto iter = filament_to_print_instances.begin(); iter != filament_to_print_instances.end(); ++iter) {
        for (const InstanceToPrint &instance : iter->second.first) {
            layer_object_label_ids.insert(instance.label_object_id);
        }
    }

    m_farthest_point_timelapse.layer_object_label_ids = layer_object_label_ids;

    // skip_pos_pick: when true the head takes an inline photo at its current spot instead of moving to a
    // picked safe position. Delegates to the extracted member so the per-extrusion farthest-point hook in
    // _extrude() shares the exact same generation path. Every existing call site uses the default (false).
    auto insert_timelapse_gcode = [this, print_z, &print, &most_used_extruder, &layer_object_label_ids,&printed_objects = std::as_const(m_printed_objects)](bool skip_pos_pick = false) -> std::string {
        return generate_timelapse_gcode(print, print_z, most_used_extruder, &layer_object_label_ids, &printed_objects, skip_pos_pick);
    };

    // With farthest-point-is-photo-head active, the snapshot is deferred to the inline _extrude
    // hook / layer-end fallback, so skip the layer-start placement here. The extra clause is inert (true)
    // whenever the subsystem is off → pre-existing behavior byte-for-byte.
    if (!need_insert_timelapse_gcode_for_traditional  && is_BBL_Printer()
        && !m_spiral_vase_layer
        && !(m_farthest_point_timelapse.enabled && m_farthest_point_timelapse.farthest_is_photo_head)) { // Equivalent to the timelapse gcode placed in layer_change_gcode
        if (FILAMENT_CONFIG(retract_when_changing_layer)) {
            gcode += this->retract(false, false, auto_lift_type, true);
        }
        gcode += insert_timelapse_gcode();
    }

    // A joined layer continues a tower layer whose first print is already done.
    if (m_wipe_tower && ! layer_tools.joins_wipe_tower_layer_below())
        m_wipe_tower->set_is_first_print(true);

    auto insert_wrapping_detection_gcode = [this, &print, &print_z, &most_used_extruder]() -> std::string {
        std::string wrapping_gcode;
        if (print.config().enable_wrapping_detection && !print.config().wrapping_detection_gcode.value.empty()) {
            DynamicConfig config;
            config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
            config.set_key_value("layer_z", new ConfigOptionFloat(print_z));
            config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
            config.set_key_value("most_used_physical_extruder_id", new ConfigOptionInt(m_config.physical_extruder_map.get_at(most_used_extruder)));
            config.set_key_value("curr_physical_extruder_id", new ConfigOptionInt(m_config.physical_extruder_map.get_at(m_writer.filament()->extruder_id())));
            wrapping_gcode = this->placeholder_parser_process("wrapping_detection_gcode", print.config().wrapping_detection_gcode.value, m_writer.filament()->id(), &config) +"\n";
        }
        m_writer.set_current_position_clear(false);

        double temp_z_after_tool_change;
        if (GCodeProcessor::get_last_z_from_gcode(wrapping_gcode, temp_z_after_tool_change)) {
            Vec3d pos = m_writer.get_position();
            pos(2)    = temp_z_after_tool_change;
            m_writer.set_position(pos);
        }
        return wrapping_gcode;
    };

    bool has_insert_wrapping_detection_gcode = false;

    // Extrude the skirt, brim, support, perimeters, infill ordered by the extruders.
    m_skirt_group_done.resize(print.skirt_brim_groups().size());
    m_skirt_group_multi_diameter_choice.resize(print.skirt_brim_groups().size(), { -1., (unsigned int)-1 });
    m_skirt_group_multi_diameter.resize(print.skirt_brim_groups().size());

    // Belt brim bookkeeping.  A coincident belt_brim_by_layer band must be emitted
    // exactly once, in its object's brim-filament pass; this records which have gone
    // down so the in-visit emit and the end-of-layer orphan sweep never double it.
    // Key = (LayerToPrint index, instance_id).
    std::set<std::pair<size_t, size_t>> belt_brim_emitted;

    // Emit every ORDINARY-layer apron band (belt_brim_prologue band coinciding with an
    // object/support layer) whose brim filament is this pass's extruder, so each band
    // prints in the correct tool's pass (Finding B).  extruder_id is 0-based (the
    // reindexed tool domain).
    auto emit_belt_brim_for_extruder = [this, &print, &layers, single_object_instance_idx](unsigned int extruder_id) -> std::string {
        return this->emit_belt_brim_bands(print, layers, single_object_instance_idx, extruder_id);
    };

    auto emit_combined_skirts = [this, &print, &layer_tools, &layer, &gcode](unsigned int extruder_id) {
        if (print.config().skirt_type == stCombined && !print.skirt_brim_groups().empty()) {
            for (size_t group_idx = 0; group_idx < print.skirt_brim_groups().size(); ++group_idx) {
                const Print::SkirtBrimGroup& group = print.skirt_brim_groups()[group_idx];
                if (group.skirt.empty())
                    continue;

                std::string skirt_gcode = generate_skirt(print, group.skirt, Point(0, 0), layer.object()->config().skirt_start_angle,
                                                          layer_tools, layer, extruder_id, m_skirt_group_done[group_idx],
                                                          m_skirt_group_multi_diameter_choice[group_idx]);
                gcode += std::move(skirt_gcode);
            }
        }
    };
    // Multi-diameter mode: the skirt layer goes to a filament whose nozzle can lay it, which need not be the one
    // that opens the layer. It is printed once that filament is loaded, as Bambu Studio does.
    const bool skirt_after_toolchange = print.uses_multiple_nozzle_diameters();

    for (unsigned int extruder_id : layer_extruders)
    {
        if (! skirt_after_toolchange)
            emit_combined_skirts(extruder_id);

        if (print.config().print_sequence == PrintSequence::ByLayer && m_enable_exclude_object && print.config().support_object_skip_flush.value) {
            std::set<size_t> all_label_ids;
            for (InstanceToPrint &instance : filament_to_print_instances[extruder_id].first)
                all_label_ids.insert(instance.label_object_id);
            // This extruder may also be printing sub-layers on behalf of a mixed slot, whose
            // instances live under the slot id. Their labels belong in the same skip set, or
            // exclude-object would not skip that geometry.
            for (const auto &grp : layer_tools.mixed_sub_layer_groups)
                for (unsigned int comp : grp.components_0based)
                    if (comp == extruder_id) {
                        auto mit = filament_to_print_instances.find(grp.mixed_slot_0based);
                        if (mit != filament_to_print_instances.end())
                            for (const InstanceToPrint &inst : mit->second.first)
                                all_label_ids.insert(inst.label_object_id);
                        break;
                    }
            // Orca: A scheduled extruder may have no object instances on this layer.
            // Clear any pending mask so it cannot be emitted for the wrong toolchange.
            m_filament_instances_code.clear();
            if (!all_label_ids.empty()) {
                std::vector<size_t> filament_instances_id(all_label_ids.begin(), all_label_ids.end());
                m_filament_instances_code = _encode_label_ids_to_base64(filament_instances_id);
            }
        }

        // The inline _extrude hook may already have taken the snapshot mid-extrusion on a
        // previous extruder; sync so we don't insert it a second time.
        has_insert_timelapse_gcode |= m_farthest_point_timelapse.inserted_this_layer;

        std::string gcode_toolchange;
        if (has_wipe_tower) {
            const bool finish_tower_layer = extruder_id == layer_tools.extruders.back() && layer_tools.in_layer_extruders.empty() &&
                                            layer_tools.wipe_tower_layer_ends;
            if (!m_wipe_tower->is_empty_wipe_tower_gcode(*this, extruder_id, finish_tower_layer)) {
                if (need_insert_timelapse_gcode_for_traditional && !has_insert_timelapse_gcode
                    && !(m_farthest_point_timelapse.enabled && m_farthest_point_timelapse.farthest_is_photo_head)) {
                    bool should_insert = true;
                    if (m_config.nozzle_diameter.values.size() == 2){
                        bool curr_is_photo_head = writer().filament() &&
                            get_extruder_id(writer().filament()->id()) == most_used_extruder;
                        // Case B (farthest point printed by a non-photo head): the firmware
                        // snapshots at the picked safe pos, so insert when leaving the photo head instead.
                        // is_case_b is false whenever the subsystem is off → should_insert == pre-existing value.
                        bool is_case_b = m_farthest_point_timelapse.enabled && !m_farthest_point_timelapse.farthest_is_photo_head;
                        should_insert = is_case_b ? !curr_is_photo_head : curr_is_photo_head;
                    }

                    if (should_insert) {
                        gcode += this->retract(false, false, auto_lift_type, true);
                        m_writer.add_object_change_labels(gcode);

                        gcode += insert_timelapse_gcode();
                        has_insert_timelapse_gcode = true;
                    }
                }

                if (print.config().enable_wrapping_detection && !has_insert_wrapping_detection_gcode) {
                    gcode += this->retract(false, false, auto_lift_type, true);
                    gcode += insert_wrapping_detection_gcode();
                    has_insert_wrapping_detection_gcode = true;
                }
                gcode_toolchange = m_wipe_tower->tool_change(*this, extruder_id, finish_tower_layer);
            }
        } else {
            // Same case-A/case-B split for the non-wipe-tower path. With the subsystem off,
            // is_case_b is false and should_insert == (curr == most_used) = pre-existing behavior.
            if (need_insert_timelapse_gcode_for_traditional &&
                !has_insert_timelapse_gcode &&
                !(m_farthest_point_timelapse.enabled && m_farthest_point_timelapse.farthest_is_photo_head) &&
                m_writer.need_toolchange(extruder_id) &&
                m_config.nozzle_diameter.values.size() == 2 &&
                writer().filament()) {
                bool curr_is_photo_head = get_extruder_id(writer().filament()->id()) == most_used_extruder;
                bool is_case_b = m_farthest_point_timelapse.enabled && !m_farthest_point_timelapse.farthest_is_photo_head;
                bool should_insert = is_case_b ? !curr_is_photo_head : curr_is_photo_head;
                if (should_insert) {
                    gcode += this->retract(false, false, auto_lift_type, true);
                    m_writer.add_object_change_labels(gcode);

                    gcode += insert_timelapse_gcode();
                    has_insert_timelapse_gcode = true;
                }
            }

            if (print.config().enable_wrapping_detection && !has_insert_wrapping_detection_gcode) {
                gcode += this->retract(false, false, auto_lift_type, true);
                gcode += insert_wrapping_detection_gcode();
                has_insert_wrapping_detection_gcode = true;
            }

            gcode_toolchange = this->set_extruder(extruder_id, print_z);
        }
        // Multi-diameter mode: a layer the tower folded into a slab above has no tower visit, the filament
        // is changed in place.
        if (has_wipe_tower && gcode_toolchange.empty() && m_wipe_tower->layer_without_tower() && m_writer.need_toolchange(extruder_id))
            gcode_toolchange = this->set_extruder(extruder_id, print_z);

        if (!gcode_toolchange.empty()) {
            // Disable vase mode for layers that has toolchange
            result.spiral_vase_enable = false;
        }
        
        gcode += std::move(gcode_toolchange);

        // let analyzer tag generator aware of a role type change
        if (layer_tools.has_wipe_tower && m_wipe_tower) {
            m_last_processor_extrusion_role = erWipeTower;
            m_retract_after_last_path = false;
        }

        if (skirt_after_toolchange) {
            const Vec2d saved_origin = m_origin;
            emit_combined_skirts(extruder_id);
            this->set_origin(saved_origin);
        }

        // Belt printers: now that this pass's tool is selected, lay down any ordinary-layer
        // apron band whose brim filament is this extruder, before the object extrusion at
        // this Z (brim goes down first, with the correct tool).  Restore the origin so the
        // object-setup code below is unaffected.
        if (print.has_belt_brim()) {
            const Vec2d saved_origin = m_origin;
            gcode += emit_belt_brim_for_extruder(extruder_id);
            this->set_origin(saved_origin);
        }

        // A chosen brim filament may print nothing else on its objects, so their brims go down at the start of its pass.
        if (first_layer || multi_diameter) {
            const Vec2d saved_origin = m_origin;
            for (const LayerToPrint &ltp : layers) {
                const PrintObject *object = ltp.original_object;
                if (object == nullptr || object->config().brim_filament_id.value <= 0 || object->has_belt_brim() ||
                    ! is_object_brim_layer(ltp.object_layer))
                    continue;
                const size_t i_begin = single_object_instance_idx == size_t(-1) ? 0 : single_object_instance_idx;
                const size_t i_end   = single_object_instance_idx == size_t(-1) ? object->instances().size() : single_object_instance_idx + 1;
                for (size_t i = i_begin; i < i_end && i < object->instances().size(); ++i)
                    gcode += generate_object_brim(print, *object, i, true, extruder_id, ltp.object_layer);
            }
            this->set_origin(saved_origin);
        }

        auto &filament_plan = filament_to_print_instances[extruder_id];
        std::vector<InstanceToPrint>     &instances_to_print = filament_plan.first;
        const std::vector<InstanceVisit> &instance_visits    = filament_plan.second;

        // We are almost ready to print. However, we must go through all the objects twice to print the overridden extrusions first (infill/perimeter wiping feature):
        std::vector<ObjectByExtruder::Island::Region> by_region_per_copy_cache;
        for (int print_wipe_extrusions = is_anything_overridden; print_wipe_extrusions>=0; --print_wipe_extrusions) {
            if (is_anything_overridden && print_wipe_extrusions == 0)
                gcode+="; PURGING FINISHED\n";

            for (const InstanceVisit &visit : instance_visits) {
                InstanceToPrint &instance_to_print = instances_to_print[visit.instance_idx];
                const auto& inst = instance_to_print.print_object.instances()[instance_to_print.instance_id];
                const LayerToPrint &layer_to_print = layers[instance_to_print.layer_id];
                if (visit.first_visit && print_wipe_extrusions == (is_anything_overridden ? 1 : 0)) {
                    gcode += generate_object_skirt_group(print, instance_to_print.print_object, instance_to_print.instance_id, layer_tools, layer, extruder_id);
                    const PrintObject &vobj = instance_to_print.print_object;
                    if (vobj.has_belt_brim()) {
                        // Coincident belt brim: emit once, only in this object's brim-filament
                        // pass (extruder_id and belt_brim_filament()-1 are both 0-based here),
                        // and dedup on the LayerToPrint index (not Layer::id()) so the orphan
                        // sweep below never re-emits it.
                        if (extruder_id == (unsigned int)(vobj.belt_brim_filament() - 1) &&
                            belt_brim_emitted.insert({ instance_to_print.layer_id, instance_to_print.instance_id }).second)
                            gcode += generate_object_brim(print, vobj, instance_to_print.instance_id, first_layer, extruder_id,
                                                          layer_to_print.object_layer);
                    } else {
                        gcode += generate_object_brim(print, vobj, instance_to_print.instance_id, is_object_brim_layer(layer_to_print.object_layer),
                                                      extruder_id, layer_to_print.object_layer);
                    }
                }

                // To control print speed of the 1st object layer printed over raft interface.
                bool object_layer_over_raft = layer_to_print.object_layer && layer_to_print.object_layer->id() > 0 &&
                    instance_to_print.print_object.slicing_parameters().raft_layers() == layer_to_print.object_layer->id();
                m_config.apply(print.default_region_config());
                m_config.apply(instance_to_print.print_object.config(), true);
                m_layer = layer_to_print.layer();
                m_object_layer_over_raft = object_layer_over_raft;
                if (m_config.reduce_crossing_wall)
                    m_avoid_crossing_perimeters.init_layer(*m_layer);

                if (this->config().gcode_label_objects) {
                    gcode += std::string("; printing object ") + instance_to_print.print_object.model_object()->name +
                             " id:" + std::to_string(instance_to_print.print_object.get_id()) + " copy " +
                             std::to_string(inst.id) + "\n";
                }
                // exclude objects
                if (m_enable_exclude_object) {
                    m_object_labels = this->exclude_object_labels(instance_to_print);
                    m_writer.set_object_start_str(m_object_labels.first);
                }

                // Orca(#7946): set current obj regardless of the `enable_overhang_speed` value, because
                // `enable_overhang_speed` is a PrintRegionConfig and here we don't have a region yet.
                // And no side effect doing this even if `enable_overhang_speed` is off, so don't bother
                // checking anything here.
                m_extrusion_quality_estimator.set_current_object(&instance_to_print.print_object);
                if (m_config.gcode_overhangs) {
                    m_wall_overhang_estimator.set_current_object(&instance_to_print.print_object);
                    m_infill_overhang_estimator.set_current_object(&instance_to_print.print_object);
                }

                // When starting a new object, use the external motion planner for the first travel move.
                const Point &offset = instance_to_print.print_object.instances()[instance_to_print.instance_id].shift;
                std::pair<const PrintObject*, Point> this_object_copy(&instance_to_print.print_object, offset);
                if (m_last_obj_copy != this_object_copy)
                    m_avoid_crossing_perimeters.use_external_mp_once();
                m_last_obj_copy = this_object_copy;
                this->set_origin(unscale(offset));
                this->on_set_origin(&instance_to_print.print_object, offset);
                if (visit.first_visit && instance_to_print.object_by_extruder.support != nullptr) {
                    m_layer = layers[instance_to_print.layer_id].support_layer;
                    m_object_layer_over_raft = false;

                    // When starting a new object, use the external motion planner for the first travel move.
                    const Point& offset = instance_to_print.print_object.instances()[instance_to_print.instance_id].shift;
                    std::pair<const PrintObject*, Point> this_object_copy(&instance_to_print.print_object, offset);
                    if (m_last_obj_copy != this_object_copy)
                        m_avoid_crossing_perimeters.use_external_mp_once();
                    m_last_obj_copy = this_object_copy;
                    this->set_origin(unscale(offset));
                    this->on_set_origin(&instance_to_print.print_object, offset);
                    ExtrusionEntityCollection support_eec;

                    // BBS
                    WipingExtrusions& wiping_extrusions = const_cast<LayerTools&>(layer_tools).wiping_extrusions();
                    bool support_overridden = wiping_extrusions.is_support_overridden(layer_to_print.original_object);
                    bool support_intf_overridden = wiping_extrusions.is_support_interface_overridden(layer_to_print.original_object);

                    ExtrusionRole support_extrusion_role = instance_to_print.object_by_extruder.support_extrusion_role;
                    bool is_overridden = support_extrusion_role == erSupportMaterialInterface ? support_intf_overridden : support_overridden;
                    if (is_overridden == (print_wipe_extrusions != 0)) {
                        gcode += this->extrude_support(
                            // support_extrusion_role is erSupportMaterial, erSupportTransition, erSupportMaterialInterface or erMixed for all extrusion paths.
                            *instance_to_print.object_by_extruder.support, support_extrusion_role);

                        // Make sure ironing is the last
                        if (support_extrusion_role == erMixed || support_extrusion_role == erSupportMaterialInterface) {
                            gcode += this->extrude_support(*instance_to_print.object_by_extruder.support, erIroning);
                        }
                    }

                    m_layer = layer_to_print.layer();
                    m_object_layer_over_raft = object_layer_over_raft;
                }
                // Sequential tool path ordering of multiple parts within the same object, aka. perimeter tracking (#5511)
                // Island print order. Use the islands the tour assigned to this visit; if none,
                // chain all islands nearest-neighbor from the current nozzle position (last_pos(),
                // in this instance's frame after set_origin() above). Empty islands are skipped;
                // the trailing catch-all island has no centroid to chain by and always goes last.
                std::vector<ObjectByExtruder::Island> &islands = instance_to_print.object_by_extruder.islands;
                std::vector<size_t> island_order;
                island_order.reserve(visit.islands.size());
                for (size_t idx : visit.islands)   // Never index past the islands (see IslandOrderCacheEntry)
                    if (idx < islands.size())
                        island_order.emplace_back(idx);
                    else
                        BOOST_LOG_TRIVIAL(error) << "island tour refers to island " << idx << " of " << islands.size() << ", skipped";
                if (island_order.empty()) {
                    island_order.reserve(islands.size());
                    if (layer_to_print.object_layer != nullptr && islands.size() == layer_to_print.object_layer->lslices.size() + 1) {
                        for (size_t i = 0; i + 1 < islands.size(); ++i)
                            if (!islands[i].by_region.empty())
                                island_order.emplace_back(i);
                        if (island_order.size() > 1) {
                            Points island_centroids;
                            island_centroids.reserve(island_order.size());
                            for (size_t i : island_order)
                                island_centroids.emplace_back(layer_to_print.object_layer->lslices[i].contour.centroid());
                            const Point start_near = this->last_pos();
                            std::vector<size_t> chain = chain_points(island_centroids, this->last_pos_defined() ? &start_near : nullptr);
                            std::vector<size_t> ordered;
                            ordered.reserve(island_order.size());
                            for (size_t k : chain)
                                ordered.emplace_back(island_order[k]);
                            island_order = std::move(ordered);
                        }
                        if (!islands.back().by_region.empty())
                            island_order.emplace_back(islands.size() - 1);
                    } else {
                        // Unexpected islands layout, keep the stored order.
                        for (size_t i = 0; i < islands.size(); ++i)
                            island_order.emplace_back(i);
                    }
                }
                for (size_t island_idx : island_order) {
                    ObjectByExtruder::Island &island = islands[island_idx];
                    const auto& by_region_specific = is_anything_overridden ? island.by_region_per_copy(by_region_per_copy_cache, static_cast<unsigned int>(instance_to_print.instance_id), extruder_id, print_wipe_extrusions != 0) : island.by_region;
                    // When starting a new object, use the external motion planner for the first travel move.
                    const Point& offset = instance_to_print.print_object.instances()[instance_to_print.instance_id].shift;
                    std::pair<const PrintObject*, Point> this_object_copy(&instance_to_print.print_object, offset);
                    if (m_last_obj_copy != this_object_copy)
                        m_avoid_crossing_perimeters.use_external_mp_once();
                    m_last_obj_copy = this_object_copy;
                    this->set_origin(unscale(offset));
                    this->on_set_origin(&instance_to_print.print_object, offset);
                    //FIXME the following code prints regions in the order they are defined, the path is not optimized in any way.

                    auto has_infill = [](const std::vector<ObjectByExtruder::Island::Region> &by_region) {
                        for (auto region : by_region) {
                            if (!region.infills.empty())
                                return true;
                        }
                        return false;
                    };
                    {
                        // Orca: first the waves, which the walls around them hold on to.
                        gcode += this->extrude_infill(print, by_region_specific, false, true);
                        // Print perimeters of regions that has is_infill_first == false
                        gcode += this->extrude_perimeters(print, by_region_specific, first_layer, false);
                        if (!has_wipe_tower && need_insert_timelapse_gcode_for_traditional && printer_structure == PrinterStructure::psI3
                            && !has_insert_timelapse_gcode && has_infill(by_region_specific)) {
                            gcode += this->retract(false, false, auto_lift_type, true);

                            gcode += insert_timelapse_gcode();
                            has_insert_timelapse_gcode = true;
                        }
                        // Then print infill
                        gcode += this->extrude_infill(print, by_region_specific, false);
                        // Then the walls left hanging in mid air, now that the infill can anchor them
                        gcode += this->extrude_perimeters(print, by_region_specific, first_layer, false, true);
                        // Then print perimeters of regions that has is_infill_first == true
                        gcode += this->extrude_perimeters(print, by_region_specific, first_layer, true);
                    }
                    // ironing
                    gcode += this->extrude_infill(print,by_region_specific, true);
                }

                if (this->config().gcode_label_objects) {
                    gcode += std::string("; stop printing object ") +
                             instance_to_print.print_object.model_object()->name +
                             " id:" + std::to_string(instance_to_print.print_object.get_id()) + " copy " +
                             std::to_string(inst.id) + "\n";
                }
                // exclude objects
                // Don't set m_gcode_label_objects_end if you don't had to write the m_gcode_label_objects_start.
                if (!m_writer.is_object_start_str_empty()) {
                    m_writer.set_object_start_str("");
                } else if (m_enable_exclude_object)
                    m_writer.set_object_end_str(m_object_labels.second);
                m_object_labels = {};
            }
        }

        // Mixed-color sublayer extrusion: if this extruder is a component of a mixed sublayer
        // group, extrude the mixed slot's geometry at the appropriate sub-Z with scaled flow.
        // Ported from BambuStudio and adapted to Orca's instance loop and its finer-grained
        // per-role region filament options.
        for (const auto &grp : layer_tools.mixed_sub_layer_groups) {
            int sub_idx = -1;
            for (size_t k = 0; k < grp.components_0based.size(); ++k) {
                if (grp.components_0based[k] == extruder_id) {
                    sub_idx = static_cast<int>(k);
                    break;
                }
            }
            if (sub_idx < 0)
                continue;

            auto mixed_instances_it = filament_to_print_instances.find(grp.mixed_slot_0based);
            if (mixed_instances_it == filament_to_print_instances.end() || mixed_instances_it->second.first.empty())
                continue;

            double lh = grp.layer_height > 0. ? grp.layer_height : static_cast<double>(height);
            double cumulative_h = 0.0;
            for (int i = 0; i < sub_idx; ++i)
                cumulative_h += grp.sub_heights[i];
            double default_sub_h = grp.sub_heights[sub_idx];
            double default_sub_z = print_z - lh + cumulative_h + default_sub_h;

            m_sub_layer_flow_ratio = default_sub_h / lh;
            m_sub_layer_height     = default_sub_h;
            m_nominal_z            = default_sub_z;

            gcode += this->set_extruder(extruder_id, default_sub_z);

            for (InstanceToPrint &instance_to_print : mixed_instances_it->second.first) {
                const bool use_per_volume = grp.is_gradient
                    && !grp.per_volume_gradient.empty()
                    && std::any_of(grp.per_volume_gradient.begin(), grp.per_volume_gradient.end(),
                                   [&](const auto &kv) { return kv.first.obj == &instance_to_print.print_object; });

                // --- Shared instance preamble (mirrors Orca's main instance loop) ---
                const LayerToPrint &layer_to_print = layers[instance_to_print.layer_id];
                const auto &inst = instance_to_print.print_object.instances()[instance_to_print.instance_id];

                bool object_layer_over_raft = layer_to_print.object_layer && layer_to_print.object_layer->id() > 0 &&
                    instance_to_print.print_object.slicing_parameters().raft_layers() == layer_to_print.object_layer->id();
                m_config.apply(print.default_region_config());
                m_config.apply(instance_to_print.print_object.config(), true);
                m_layer = layer_to_print.layer();
                m_object_layer_over_raft = object_layer_over_raft;
                if (m_config.reduce_crossing_wall)
                    m_avoid_crossing_perimeters.init_layer(*m_layer);

                if (this->config().gcode_label_objects) {
                    gcode += std::string("; printing object ") + instance_to_print.print_object.model_object()->name +
                             " id:" + std::to_string(instance_to_print.print_object.get_id()) + " copy " +
                             std::to_string(inst.id) + "\n";
                }
                if (m_enable_exclude_object) {
                    m_object_labels = this->exclude_object_labels(instance_to_print);
                    m_writer.set_object_start_str(m_object_labels.first);
                }

                m_extrusion_quality_estimator.set_current_object(&instance_to_print.print_object);
                if (m_config.gcode_overhangs) {
                    m_wall_overhang_estimator.set_current_object(&instance_to_print.print_object);
                    m_infill_overhang_estimator.set_current_object(&instance_to_print.print_object);
                }

                const Point &offset = inst.shift;
                std::pair<const PrintObject*, Point> this_object_copy(&instance_to_print.print_object, offset);
                if (m_last_obj_copy != this_object_copy)
                    m_avoid_crossing_perimeters.use_external_mp_once();
                m_last_obj_copy = this_object_copy;
                this->set_origin(unscale(offset));
                // Same as the main instance loop: a belt printer rotates the origin through
                // the belt transform (BeltGCode::on_set_origin).
                this->on_set_origin(&instance_to_print.print_object, offset);

                // --- Build emission plan ---
                // Each entry represents one travel_to_z + extrude pass. Per-object mode produces
                // exactly 1 entry (all regions, single sub_z); per-volume mode produces N entries
                // for tagged volumes plus an optional entry for untagged residue.
                struct SubLayerEmitEntry {
                    double sub_h;
                    double sub_z;
                    std::function<bool(size_t region_idx)> region_filter;
                    bool skip = false;
                };
                std::vector<SubLayerEmitEntry> emit_plan;

                auto compute_sub_zh = [&](double r1, double r2, double &out_sub_h, double &out_sub_z) {
                    std::vector<double> sub_heights_local(grp.components_0based.size());
                    for (size_t ci = 0; ci < grp.components_0based.size(); ++ci)
                        sub_heights_local[ci] = (static_cast<int>(ci) == grp.gradient_first_sorted_idx) ? r1 * lh : r2 * lh;
                    double cum = 0.0;
                    for (int ci = 0; ci < sub_idx; ++ci)
                        cum += sub_heights_local[ci];
                    out_sub_h = sub_heights_local[sub_idx];
                    out_sub_z = print_z - lh + cum + out_sub_h;
                };

                auto gradient_ratios = [](const auto &g) -> std::pair<double, double> {
                    double t  = (g.total_layers > 0) ? (2.0 * g.current_idx + 1.0) / (2.0 * g.total_layers) : 0.5;
                    // Custom curve wins over linear range when present; OFF path stays bit-identical.
                    double r1 = g.curve.empty()
                                ? (g.gradient_start + (g.gradient_end - g.gradient_start) * t)
                                : sample_gradient_curve(g.curve, t);
                    return {r1, 1.0 - r1};
                };

                // Orca splits BBS's three role filaments into five; a region belongs to the slot
                // when any of its roles is assigned to it.
                auto region_uses_slot = [](const PrintRegionConfig &rcfg, unsigned int slot_1b) {
                    return (unsigned int)rcfg.outer_wall_filament_id.value     == slot_1b
                        || (unsigned int)rcfg.inner_wall_filament_id.value     == slot_1b
                        || (unsigned int)rcfg.sparse_infill_filament_id.value  == slot_1b
                        || (unsigned int)rcfg.internal_solid_filament_id.value == slot_1b
                        || (unsigned int)rcfg.top_surface_filament_id.value    == slot_1b
                        || (unsigned int)rcfg.bottom_surface_filament_id.value == slot_1b;
                };

                double obj_sub_z = default_sub_z;

                if (use_per_volume) {
                    const PrintObject *po = &instance_to_print.print_object;
                    const unsigned int slot_1b = grp.mixed_slot_0based + 1;

                    // Discover tagged volumes and untagged presence for this instance.
                    std::set<ObjectID> tagged_volumes_present;
                    bool has_untagged_for_slot = false;
                    for (ObjectByExtruder::Island &island : instance_to_print.object_by_extruder.islands) {
                        for (size_t r = 0; r < island.by_region.size(); ++r) {
                            const auto &region = island.by_region[r];
                            if (region.perimeters.empty() && region.infills.empty())
                                continue;
                            const PrintRegion &pr = print.get_print_region(r);
                            if (!region_uses_slot(pr.config(), slot_1b))
                                continue;
                            ObjectID vid = pr.gradient_volume_id();
                            if (vid.valid())
                                tagged_volumes_present.insert(vid);
                            else
                                has_untagged_for_slot = true;
                        }
                    }

                    // One entry per tagged volume.
                    for (const ObjectID &target_vid : tagged_volumes_present) {
                        auto vg_it = grp.per_volume_gradient.find({po, target_vid});
                        if (vg_it == grp.per_volume_gradient.end())
                            continue;
                        const auto &vg = vg_it->second;
                        auto [r1, r2] = gradient_ratios(vg);

                        bool vol_no_split = false;
                        bool skip_entry   = false;
                        const size_t n = grp.components_0based.size();
                        if (n == 2 && vg.current_idx + 1 == vg.total_layers) {
                            const size_t dom_idx = (r1 >= r2) ? 0 : 1;
                            const unsigned int first_sorted_comp = grp.components_0based[grp.gradient_first_sorted_idx];
                            const unsigned int other_comp = grp.components_0based[1 - grp.gradient_first_sorted_idx];
                            const unsigned int dom_0b = (dom_idx == 0) ? first_sorted_comp : other_comp;
                            const unsigned int oth_0b = (dom_idx == 0) ? other_comp : first_sorted_comp;
                            if (dom_0b < oth_0b) {
                                vol_no_split = true;
                                if (extruder_id != dom_0b)
                                    skip_entry = true;
                            }
                        }

                        double vol_sub_h = default_sub_h;
                        double vol_sub_z = default_sub_z;
                        if (vol_no_split) {
                            vol_sub_h = lh;
                            vol_sub_z = print_z;
                        } else {
                            compute_sub_zh(r1, r2, vol_sub_h, vol_sub_z);
                        }

                        emit_plan.push_back({vol_sub_h, vol_sub_z,
                            [target_vid, &print](size_t r) {
                                return print.get_print_region(r).gradient_volume_id() == target_vid;
                            },
                            skip_entry});
                    }

                    // Optional entry for untagged regions (modifier / painted / fuzzy_skin).
                    if (has_untagged_for_slot) {
                        double obj_sub_h = default_sub_h;
                        auto og_it = grp.per_object_gradient.find(po);
                        if (og_it != grp.per_object_gradient.end()) {
                            auto [r1, r2] = gradient_ratios(og_it->second);
                            compute_sub_zh(r1, r2, obj_sub_h, obj_sub_z);
                        }
                        emit_plan.push_back({obj_sub_h, obj_sub_z,
                            [&print](size_t r) {
                                return !print.get_print_region(r).gradient_volume_id().valid();
                            },
                            false});
                    }
                } else {
                    // Legacy per-object path: single entry, no region filter.
                    double legacy_sub_h = default_sub_h;
                    obj_sub_z = default_sub_z;
                    if (grp.is_gradient) {
                        auto og_it = grp.per_object_gradient.find(&instance_to_print.print_object);
                        if (og_it != grp.per_object_gradient.end()) {
                            auto [r1, r2] = gradient_ratios(og_it->second);
                            compute_sub_zh(r1, r2, legacy_sub_h, obj_sub_z);
                        }
                    }
                    emit_plan.push_back({legacy_sub_h, obj_sub_z, nullptr, false});
                }

                // --- Unified emission loop ---
                auto plan_has_infill = [](const std::vector<ObjectByExtruder::Island::Region> &by_region) {
                    for (const auto &r : by_region)
                        if (!r.infills.empty())
                            return true;
                    return false;
                };

                for (auto &entry : emit_plan) {
                    if (entry.skip)
                        continue;
                    m_sub_layer_flow_ratio = entry.sub_h / lh;
                    m_sub_layer_height     = entry.sub_h;
                    // A mixed slot repeats its infill at each sub-Z. Use the actual region heights:
                    // a gradient may collapse to one full-height pass or skip a component.
                    m_repeated_sub_layer = entry.sub_z - entry.sub_h > print_z - lh + EPSILON;
                    m_nominal_z            = entry.sub_z;
                    // Use the same lazy-Z mechanism as change_layer(): set the flag so travel_to
                    // fires even when m_last_pos coincides with the first extrusion point,
                    // ensuring Z reaches sub_z on the travel to it.
                    m_need_change_layer_lift_z = true;

                    for (ObjectByExtruder::Island &island : instance_to_print.object_by_extruder.islands) {
                        const auto &src = island.by_region;
                        std::vector<ObjectByExtruder::Island::Region> subset_storage;
                        if (entry.region_filter) {
                            subset_storage.resize(src.size());
                            for (size_t r = 0; r < src.size(); ++r)
                                if (entry.region_filter(r))
                                    subset_storage[r] = src[r];
                        }
                        const auto &by_region_specific = entry.region_filter ? subset_storage : src;

                        // Orca resolves infill-first per region inside extrude_perimeters()
                        // (unlike BBS, which branches on a single global flag), so mirror the
                        // main instance loop's ordering exactly.
                        gcode += this->extrude_infill(print, by_region_specific, false, true);
                        gcode += this->extrude_perimeters(print, by_region_specific, first_layer, false);
                        if (!has_wipe_tower && need_insert_timelapse_gcode_for_traditional
                            && printer_structure == PrinterStructure::psI3
                            && !has_insert_timelapse_gcode && plan_has_infill(by_region_specific)) {
                            gcode += this->retract(false, false, auto_lift_type, true);
                            gcode += insert_timelapse_gcode();
                            has_insert_timelapse_gcode = true;
                        }
                        gcode += this->extrude_infill(print, by_region_specific, false);
                        gcode += this->extrude_perimeters(print, by_region_specific, first_layer, false, true);
                        gcode += this->extrude_perimeters(print, by_region_specific, first_layer, true);
                        // ironing
                        gcode += this->extrude_infill(print, by_region_specific, true);
                    }
                }

                // --- Shared support ---
                if (instance_to_print.object_by_extruder.support && !instance_to_print.object_by_extruder.support->empty()) {
                    if (use_per_volume) {
                        m_nominal_z = obj_sub_z;
                        m_need_change_layer_lift_z = true;
                    }
                    ExtrusionRole support_role = instance_to_print.object_by_extruder.support_extrusion_role;
                    gcode += this->extrude_support(*instance_to_print.object_by_extruder.support, support_role);
                    // Make sure ironing is the last (Orca names this role erIroning, not erSupportIroning).
                    if (support_role == erMixed || support_role == erSupportMaterialInterface)
                        gcode += this->extrude_support(*instance_to_print.object_by_extruder.support, erIroning);
                }

                // --- Shared instance footer (mirrors Orca's main instance loop) ---
                if (!m_writer.is_object_start_str_empty()) {
                    m_writer.set_object_start_str("");
                } else if (m_enable_exclude_object)
                    m_writer.set_object_end_str(m_object_labels.second);
                m_object_labels = {};
            }

            m_sub_layer_flow_ratio = 0.0;
            m_sub_layer_height     = 0.0;
            m_repeated_sub_layer   = false;
        }
        // Flush any pending object end label before leaving the sublayer block, otherwise the
        // wipe tower's add_object_end_labels may consume it into a local temp string and the
        // M625 would be lost for BBL printers.
        if (!layer_tools.mixed_sub_layer_groups.empty()) {
            m_writer.add_object_end_labels(gcode);
            m_nominal_z = print_z;
            m_need_change_layer_lift_z = true;
        }

    }

    // The codes that come after the last extrusion of the layer.
    while (m_in_layer.layer_tools != nullptr)
        gcode += this->emit_in_layer_code(false);

    // Belt brim orphan sweep (Finding C).  A coincident belt_brim_by_layer band lives on
    // an object layer, but that layer can yield no InstanceVisit above - a zero-extrusion
    // lead-in slice with no coinciding support - so the in-visit emit never fired and the
    // band would be dropped.  Emit any such band exactly once here, keyed the same way as
    // the in-visit emit so already-printed bands are skipped.  These orphan layers carry
    // no object material, so ending on the brim's position is harmless; we still save and
    // restore m_origin, and only toolchange when the brim filament differs from the active
    // one - a no-op on single-extruder prints, keeping their output unchanged.
    if (print.has_belt_brim()) {
        const Vec2d saved_origin = m_origin;
        for (const LayerToPrint &ltp : layers) {
            const PrintObject *obj = ltp.original_object;
            if (obj == nullptr || ! obj->has_belt_brim() || ltp.object_layer == nullptr)
                continue;
            const size_t       ltp_idx = size_t(&ltp - layers.data());
            const unsigned int brim0   = (unsigned int)(obj->belt_brim_filament() - 1);
            const size_t       i_begin = single_object_instance_idx == size_t(-1) ? 0 : single_object_instance_idx;
            const size_t       i_end   = single_object_instance_idx == size_t(-1) ? obj->instances().size()
                                                                                 : single_object_instance_idx + 1;
            for (size_t instance_id = i_begin; instance_id < i_end && instance_id < obj->instances().size(); ++ instance_id) {
                if (! belt_brim_emitted.insert({ ltp_idx, instance_id }).second)
                    continue;
                if (m_writer.filament() == nullptr || m_writer.filament()->id() != brim0)
                    gcode += this->set_extruder(brim0, print_z);
                gcode += generate_object_brim(print, *obj, instance_id, first_layer, brim0, ltp.object_layer);
            }
        }
        this->set_origin(saved_origin);
    }

    if (first_layer) {
        for (auto iter = by_extruder.begin(); iter != by_extruder.end(); ++iter) {
            if (!iter->second.empty())
                m_initial_layer_extruders.insert(iter->first);
        }
    }

#if 0
    // Apply spiral vase post-processing if this layer contains suitable geometry
    // (we must feed all the G-code into the post-processor, including the first
    // bottom non-spiral layers otherwise it will mess with positions)
    // we apply spiral vase at this stage because it requires a full layer.
    // Just a reminder: A spiral vase mode is allowed for a single object per layer, single material print only.
    if (m_spiral_vase)
        gcode = m_spiral_vase->process_layer(std::move(gcode));

    // Apply cooling logic; this may alter speeds.
    if (m_cooling_buffer)
        gcode = m_cooling_buffer->process_layer(std::move(gcode), this->preset_layer_index(layer.id()),
            // Flush the cooling buffer at each object layer or possibly at the last layer, even if it contains just supports (This should not happen).
            object_layer || last_layer);

    file.write(gcode);
#endif

    BOOST_LOG_TRIVIAL(trace) << "Exported layer " << layer.id() << " print_z " << print_z <<
    log_memory_info();

    // The inline _extrude hook may have taken the snapshot; sync.
    has_insert_timelapse_gcode |= m_farthest_point_timelapse.inserted_this_layer;

    // Farthest-point-is-photo-head layer-end fallback. If the head never passed within tolerance of
    // the farthest point during extrusion (so the inline hook never fired) insert the snapshot here —
    // single-extruder prints have no traditional multi-extruder fallback below. Guarded on enabled, so this
    // block never runs for a printer with the subsystem off.
    if (m_farthest_point_timelapse.enabled && m_farthest_point_timelapse.farthest_is_photo_head && !has_insert_timelapse_gcode) {
        if (FILAMENT_CONFIG(retract_when_changing_layer)) {
            gcode += this->retract(false, false, auto_lift_type, true);
        }
        m_writer.add_object_change_labels(gcode);
        gcode += insert_timelapse_gcode();
        has_insert_timelapse_gcode = true;
    }

    if (need_insert_timelapse_gcode_for_traditional && !has_insert_timelapse_gcode) {
        // The traditional model of thin-walled object will have flaws for I3
        if (m_support_traditional_timelapse
            && printer_structure == PrinterStructure::psI3
            && m_config.timelapse_type.value == TimelapseType::tlTraditional)
            m_support_traditional_timelapse = false;

        // The traditional model will have flaws for multi_extruder when switching extruder
        if (m_config.nozzle_diameter.values.size() == 2
            && m_support_traditional_timelapse
            && m_config.timelapse_type.value == TimelapseType::tlTraditional
            && (writer().filament() && get_extruder_id(writer().filament()->id()) != most_used_extruder)) {
            m_support_traditional_timelapse = false;
        }
        if (FILAMENT_CONFIG(retract_when_changing_layer)) {
            gcode += this->retract(false, false, auto_lift_type, true);
        }
        m_writer.add_object_change_labels(gcode);

        gcode += insert_timelapse_gcode();
    }

    result.gcode = std::move(gcode);
    result.cooling_buffer_flush = object_layer || raft_layer || last_layer;
    return result;
}

void GCode::apply_print_config(const PrintConfig &print_config)
{
    m_writer.apply_print_config(print_config);
    m_config.apply(print_config);
    m_scaled_resolution = scaled<double>(print_config.resolution.value);
    m_enable_exclude_object = m_config.exclude_object;

#if ORCA_CHECK_GCODE_PLACEHOLDERS
    // If the gcode value is empty, set a value so that the check code within the parser is run
    for (auto opt : std::initializer_list<ConfigOptionString*>{
             &m_config.machine_start_gcode,
             &m_config.machine_end_gcode,
             &m_config.before_layer_change_gcode,
             &m_config.layer_change_gcode,
             &m_config.time_lapse_gcode,
             &m_config.change_filament_gcode,
             &m_config.change_extrusion_role_gcode,
             &m_config.process_change_extrusion_role_gcode,
             &m_config.printing_by_object_gcode,
             &m_config.machine_pause_gcode,
             &m_config.template_custom_gcode,
         }) {
        if (opt->empty())
            opt->set(new ConfigOptionString(";VALUE FOR TESTING"));
    }
    for (auto opt : std::initializer_list<ConfigOptionStrings*>{
             &m_config.filament_start_gcode,
             &m_config.filament_end_gcode,
             &m_config.filament_change_extrusion_role_gcode
         }) {
        if (opt->empty())
            for (int i = 0; i < opt->size(); ++i)
                opt->set_at(new ConfigOptionString(";VALUE FOR TESTING"), i, 0);
    }
#endif
}

void GCode::append_full_config(const Print &print, std::string &str)
{
    DynamicPrintConfig cfg = print.full_print_config();
    if (!print.config().handle_hotend_as_extruder)
        cfg.erase("hotend_cooling_rate_on_rack");
    if (print.config().prime_tower_line_width.value == 0.)
        cfg.erase("prime_tower_line_width");
    if (print.config().prime_tower_line_ironing.value)
        cfg.erase("prime_tower_line_ironing");
    if (print.config().prime_tower_feedrate_factor.value == 1.)
        cfg.erase("prime_tower_feedrate_factor");
    const auto &wipe_curves = print.config().filament_prime_tower_speed_factor_curve.values;
    if (std::all_of(wipe_curves.begin(), wipe_curves.end(), [](const std::string &curve) { return curve.empty(); }))
        cfg.erase("filament_prime_tower_speed_factor_curve");
    { // correct the flush_volumes_matrix with flush_multiplier values
        // Fast purge mode uses flush_multiplier_fast; Default is inert.
        std::vector<double> temp_cfg_flush_multiplier = (print.config().prime_volume_mode == PrimeVolumeMode::pvmFast)
                                                            ? cfg.option<ConfigOptionFloats>("flush_multiplier_fast")->values
                                                            : cfg.option<ConfigOptionFloats>("flush_multiplier")->values;
        std::vector<double> temp_flush_volumes_matrix = cfg.option<ConfigOptionFloats>("flush_volumes_matrix")->values;
        auto                temp_filament_color       = cfg.option<ConfigOptionStrings>("filament_colour")->values;
        size_t              heads_count_tmp           = temp_cfg_flush_multiplier.size(),
               matrix_value_count                     = heads_count_tmp == 0 ? 0 : temp_flush_volumes_matrix.size() / heads_count_tmp,
               filament_count_tmp                     = temp_filament_color.size();
        if (filament_count_tmp * filament_count_tmp * heads_count_tmp == temp_flush_volumes_matrix.size()) {
            for (size_t idx = 0; idx < heads_count_tmp; ++idx) {
                double temp_cfg_flush_multiplier_idx = temp_cfg_flush_multiplier[idx];
                size_t temp_begin_t = idx * matrix_value_count, temp_end_t = (idx + 1) * matrix_value_count;
                std::transform(temp_flush_volumes_matrix.begin() + temp_begin_t, temp_flush_volumes_matrix.begin() + temp_end_t,
                               temp_flush_volumes_matrix.begin() + temp_begin_t,
                               [temp_cfg_flush_multiplier_idx](double inputx) { return std::round(inputx * temp_cfg_flush_multiplier_idx); });
            }
            cfg.option<ConfigOptionFloats>("flush_volumes_matrix")->values = temp_flush_volumes_matrix;
        } else if (filament_count_tmp == 1) {
        } // Not applicable to flush matrix situations
        else { // flush_volumes_matrix value count error?
            throw Slic3r::SlicingError(_(L("Flush volumes matrix does not match the correct size!")));
        }
    }
    // filament_map_2 (the per-filament (extruder x volume-type) slot map) is computed during apply /
    // write-back and lives in the applied print config only; the pre-expansion snapshot this dump is
    // built from still carries the registered default. Copy the real values so the header line is
    // diagnostic (nothing parses it back).
    cfg.option<ConfigOptionInts>("filament_map_2", true)->values = print.config().filament_map_2.values;
    // Sorted list of config keys, which shall not be stored into the G-code. Initializer list.
    static const std::set<std::string_view> banned_keys( {
        // filament_extruder_compatibility is a device-side (blacklist) compatibility hint read from the
        // loaded presets, never consumed by slicing or firmware. Keep it out of the G-code config block so
        // the config key stays inert to g-code (byte-identical output).
        "filament_extruder_compatibility"sv,
        "filament_dev_value_count"sv, // Slot boundaries belong to the project, not the G-code.
        // The fast-purge / prime-volume-mode keys are new static-member registrations. Excluding them from
        // the config block keeps registration byte-identical for the shipping fleet (default
        // prime_volume_mode==Default leaves the slicing body unchanged; only the config-dump would otherwise
        // gain lines). They only affect output on the pvmFast / pvmSaving branch.
        "prime_volume_mode"sv,
        "flush_multiplier_fast"sv,
        "filament_flush_temp_fast"sv,
        "support_fast_purge_mode"sv,
        // deretract_speed_extruder_change is a device/firmware-facing machine-profile key with no slicer
        // consumer. Banning it from the g-code config dump keeps the H2D/A2L/X2D/P2S leaves that carry it
        // byte-identical, while still registering it as a known, validated config key.
        "deretract_speed_extruder_change"sv,
        // farthest_point_timelapse is a newly-registered printer key (corexy-only timelapse refinement).
        // Excluding it from the config block keeps the config-dump byte-identical for the whole shipping
        // fleet — otherwise every printer's dump would gain a `= 0` line vs the previous baseline, and
        // H2C/H2D would gain a non-timelapse `= 1` line. The key is read at slice time from m_config, so
        // banning it from the dump has no effect on the feature; the only H2C/H2D delta is the M9711/M971
        // snapshot reposition.
        "farthest_point_timelapse"sv,
        // The IMEX (IDEX/IQEX parallel printing) keys are newly-registered printer/process keys whose
        // defaults are non-nil, so leaving them in the dump would add fourteen `; imex_* = <default>`
        // lines to every printer's config block — an ordinary single-nozzle machine included. Excluding
        // them keeps the config-dump byte-identical for the whole shipping fleet; the IMEX printers pay
        // the same price the timelapse/prime-volume keys above already pay, and the active mode is still
        // visible in the body of their g-code through the injected imex_mode_gcodes macro. Every key is
        // read at slice time from m_config (get_imex_active_tools / find_imex_mode / the zone layout
        // helpers) and never parsed back out of the dump, so banning them costs the feature nothing:
        // the g-code viewer's overlay reads the loaded presets, not the config block, and the two
        // per-plate process keys round-trip through the 3MF's model_settings.config plate metadata
        // (bbs_3mf.cpp IMEX_PARALLEL_MODE_ATTR / IMEX_HEAD_FILAMENT_MAP_ATTR), not through this dump.
        "is_imex"sv,
        "imex_firmware_managed_zones"sv,
        "imex_gantry_count"sv,
        "imex_tools_per_gantry"sv,
        "imex_tool_layout"sv,
        "imex_nozzle_clearance_x"sv,
        "imex_nozzle_clearance_y"sv,
        "imex_carriage_margin"sv,
        "imex_viz_theme"sv,
        "imex_mode_names"sv,
        "imex_mode_active_tools"sv,
        "imex_mode_gcodes"sv,
        "imex_parallel_mode"sv,
        "imex_head_filament_map"sv,
        "compatible_printers"sv,
        "compatible_prints"sv,
        "filament_colour_type"sv,
        "print_host"sv,
        "print_host_webui"sv,
        "printhost_apikey"sv,
        "printhost_cafile"sv,
        "printhost_user"sv,
        "printhost_password"sv,
        "printhost_port"sv
    });
    // Orca: firmware that scans this block for "bed_temperature" (Anycubic Kobra) shows the enum name as the bed temperature.
    const bool ban_bed_temperature_formula = !print.is_BBL_printer();
    auto is_banned = [ban_bed_temperature_formula](const std::string &key) {
        if (ban_bed_temperature_formula && key == "bed_temperature_formula")
            return true;
        return banned_keys.find(key) != banned_keys.end();
    };
    // printer_asset_plugins and printer_plugins default to empty and are written only when set, so a
    // printer without packs keeps its block unchanged. Both are read back by PresetBundle::config_from_gcode.
    auto is_empty_plugin_list = [&cfg](const std::string &key) {
        if (key != "printer_asset_plugins" && key != "printer_plugins")
            return false;
        const ConfigOption *opt = cfg.option(key);
        return opt->type() == coStrings && static_cast<const ConfigOptionStrings *>(opt)->values.empty();
    };
    // A rack printer reads the options of its prime tower in single-diameter mode as well.
    const auto *hotend_as_extruder = cfg.option<ConfigOptionBool>("handle_hotend_as_extruder");
    const bool  rack_printer       = hotend_as_extruder != nullptr && hotend_as_extruder->value;
    std::ostringstream ss;
    for (const std::string& key : cfg.keys()) {
        // Keep single-diameter G-code byte-identical, including its serialized config block.
        if (!multi_nozzle_diameter_mode_enabled(cfg) &&
            (key == "multi_nozzle_diameter_mode" || key == "filament_diameter_map" ||
             key == "process_nozzle_diameter_mode" || key == "printer_nozzle_diameter_mode" ||
             key == "project_support_top_z_distance" || key == "project_support_bottom_z_distance"))
            continue;
        if (!multi_nozzle_diameter_mode_enabled(cfg) && !rack_printer &&
            (key == "prime_tower_tail_speed_factor" || key == "prime_tower_tail_slowdown_volume" ||
             key == "prime_tower_acceleration" || key.rfind("prime_tower_side_scrape", 0) == 0 ||
             key == "filament_idle_travel_cooling_enabled" || key == "initial_layer_infill_line_width" || key == "min_temperature_when_ec" ||
             key == "travel_short_distance_acceleration" || key == "sync_auxiliary_fan_to_second_fan"))
            continue;
        if (!is_banned(key) && !cfg.option(key)->is_nil() && !is_empty_plugin_list(key)) {
            if (key == "wipe_tower_x" || key == "wipe_tower_y") {
                ss << std::fixed << std::setprecision(3) << "; " << key << " = " << dynamic_cast<const ConfigOptionFloats*>(cfg.option(key))->get_at(print.get_plate_index()) << "\n";
            }
            if(key == "extruder_colour")
                ss << "; " << key << " = " << cfg.opt_serialize("filament_colour") << "\n";
            else
                ss << "; " << key << " = " << cfg.opt_serialize(key) << "\n";
        }
    }
    str += ss.str();
}

void GCode::set_extruders(const std::vector<unsigned int> &extruder_ids)
{
    m_writer.set_extruders(extruder_ids);

    // enable wipe path generation if any extruder has wipe enabled
    m_wipe.enable = false;
    for (auto id : extruder_ids)
        if (m_config.wipe.get_at(id)) {
            m_wipe.enable = true;
            break;
        }
}

std::optional<GCode::ToolchangePositionState> GCode::capture_toolchange_position()
{
    if (m_exclusion_volume_travel_avoidance.empty() || !m_last_pos_defined || m_writer.filament() == nullptr)
        return std::nullopt;

    const Vec2d plate_offset = m_writer.get_xy_offset().cast<double>();
    return ToolchangePositionState{
        this->point_to_gcode(m_last_pos.to_point()) - plate_offset
    };
}

void GCode::synchronize_toolchange_position(const ToolchangePositionState &before, const std::string &emitted_gcode)
{
    if (m_writer.filament() == nullptr)
        return;

    const std::optional<Vec2d> emitted_xy = emitted_xy_after_gcode(emitted_gcode, before.emitted_xy);
    if (!emitted_xy)
        return;

    // GCodeWriter stores coordinates before applying the per-plate output
    // offset. Convert the parsed file coordinates back into that space, then
    // into model space using the newly active nozzle offset.
    const Vec2d writer_xy = *emitted_xy + m_writer.get_xy_offset().cast<double>();
    Vec3d       writer_position = m_writer.get_position();
    writer_position.head<2>() = writer_xy;
    m_writer.set_position(writer_position);
    // Updating the known XY origin must not cancel Orca's deliberate
    // post-toolchange Z restore. set_last_pos() normally marks the entire
    // position as defined, so preserve the caller's state across the XY sync.
    const bool last_pos_defined = m_last_pos_defined;
    this->set_last_pos(this->gcode_to_point(writer_xy));
    m_last_pos_defined = last_pos_defined;
}

void GCode::set_origin(const Vec2d &pointf)
{
    // if origin increases (goes towards right), last_pos decreases because it goes towards left
    const Point3 translate(
        scale_(m_origin(0) - pointf(0)),
        scale_(m_origin(1) - pointf(1))
    );
    m_last_pos += translate;
    m_wipe.path.translate(translate.to_point());
    m_origin = pointf;
}

std::string GCode::preamble()
{
    std::string gcode = m_writer.preamble();

    /*  Perform a *silent* move to z_offset: we need this to initialize the Z
        position of our writer object so that any initial lift taking place
        before the first layer change will raise the extruder from the correct
        initial Z instead of 0.  */
    m_writer.travel_to_z(m_config.z_offset.value);

    return gcode;
}

// Orca: The Z of a new layer is normally written with the first travel, which is inside the label block of the
// next object. Firmware skips that block when the object is excluded. Once another object is finished, every
// remaining block may be skipped, and the hot nozzle would stay on the finished object until the end of the print.
// Printing by object is not affected: the travel to the next object is written before its label.
static bool needs_layer_z_outside_object_labels(const Print &print, coordf_t print_z)
{
    const PrintConfig &config = print.config();
    if (!config.exclude_object || print.is_BBL_printer() || config.print_sequence != PrintSequence::ByLayer ||
        !(config.gcode_flavor == gcfKlipper || labels_objects_with_m486(config.gcode_flavor)))
        return false;
    return std::any_of(print.objects().begin(), print.objects().end(), [print_z](const PrintObject *object) {
        const coordf_t object_top  = object->layers().empty() ? 0. : object->layers().back()->print_z;
        const coordf_t support_top = object->support_layers().empty() ? 0. : object->support_layers().back()->print_z;
        return std::max(object_top, support_top) < print_z - EPSILON;
    });
}

// called by GCode::process_layer()
std::string GCode::change_layer(coordf_t print_z)
{
    std::string gcode;
    if (m_layer_count > 0)
        // Increment a progress bar indicator.
        gcode += m_writer.update_progress(++ m_layer_index, m_layer_count);
    //BBS
    coordf_t z = print_z + m_config.z_offset.value;  // in unscaled coordinates
    if (FILAMENT_CONFIG(retract_when_changing_layer) && m_writer.will_move_z(z) && !m_spiral_vase_layer) {
        LiftType lift_type = this->to_lift_type(ZHopType(FILAMENT_CONFIG(z_hop_types)));
        //BBS: force to use SpiralLift when change layer if lift type is auto
        gcode += this->retract(false, false, ZHopType(FILAMENT_CONFIG(z_hop_types)) == ZHopType::zhtAuto ? LiftType::SpiralLift : lift_type);
    }

    m_writer.add_object_change_labels(gcode);

    if (m_spiral_vase || needs_layer_z_outside_object_labels(*m_curr_print, print_z)) {
        //BBS: force to normal lift immediately in spiral vase mode
        std::ostringstream comment;
        comment << "move to next layer (" << m_layer_index << ")";
        gcode += m_writer.travel_to_z(z, comment.str());
    }

    m_need_change_layer_lift_z = true;

    m_nominal_z = z;
    m_writer.get_position().z() = z;

    // forget last wiping path as wiping after raising Z is pointless
    // BBS. Dont forget wiping path to reduce stringing.
    //m_wipe.reset_path();

    return gcode;
}



static std::unique_ptr<EdgeGrid::Grid> calculate_layer_edge_grid(const Layer& layer)
{
    auto out = make_unique<EdgeGrid::Grid>();

    // Create the distance field for a layer below.
    const coord_t distance_field_resolution = coord_t(scale_(1.) + 0.5);
    out->create(layer.lslices, distance_field_resolution);
    out->calculate_sdf();
#if 0
        {
            static int iRun = 0;
            BoundingBox bbox = (*lower_layer_edge_grid)->bbox();
            bbox.min(0) -= scale_(5.f);
            bbox.min(1) -= scale_(5.f);
            bbox.max(0) += scale_(5.f);
            bbox.max(1) += scale_(5.f);
            EdgeGrid::save_png(*(*lower_layer_edge_grid), bbox, scale_(0.1f), debug_out_path("GCode_extrude_loop_edge_grid-%d.png", iRun++));
        }
#endif
    return out;
}

// Rack printers: GCode::smooth_speed_discontinuity_area() of Bambu Studio 2.9.2 (set_speed_transition() and
// split_and_mapping_speed(), preset "smooth_speed_discontinuity_area" on with "smooth_coefficient" 4 on the P3C).
// A wall that meets an overhang wall slower by more than 10 mm/s does not change speed at once: it is cut into
// steps of 0.4 mm, and the step that ends d mm from the slow wall prints no faster than
// coefficient * (sqrt(slow speed / coefficient) + d)^2. A wall slowed at both ends ramps over half its length each.
// Segment i runs from points[i] to points[i + 1] at points[i].speed. Returns whether a speed was changed.
static bool rack_smooth_speed_transition(std::vector<ProcessedPoint> &points, const double prev_speed, const double next_speed,
                                         const double coefficient)
{
    static constexpr double speed_step  = 10.;
    static constexpr double step_length = 0.4;
    if (points.size() < 2 || coefficient <= 0.)
        return false;
    std::vector<double> station(points.size(), 0.);
    for (size_t i = 1; i < points.size(); ++ i)
        station[i] = station[i - 1] + unscaled<double>((points[i].p - points[i - 1].p).cast<double>().head<2>().norm());
    const double length = station.back();
    if (length <= 0.)
        return false;
    const bool left  = prev_speed > 0. && points.front().speed - prev_speed > speed_step;
    const bool right = next_speed > 0. && points[points.size() - 2].speed - next_speed > speed_step;
    if (! left && ! right)
        return false;
    const double max_length = left && right ? 0.5 * length : length;
    double       top_speed  = 0.;
    for (size_t i = 0; i + 1 < points.size(); ++ i)
        top_speed = std::max(top_speed, double(points[i].speed));
    auto limit = [coefficient](const double slow_speed, const double distance) {
        const double x = std::sqrt(slow_speed / coefficient) + distance;
        return coefficient * x * x;
    };
    // Where the path is cut: every 0.4 mm from the slow wall until the ramp reaches the speed of the path.
    std::vector<double> cuts;
    auto add_cuts = [&](const double slow_speed, const bool from_end) {
        for (int k = 1; k * step_length < max_length; ++ k) {
            cuts.emplace_back(from_end ? length - k * step_length : k * step_length);
            if (limit(slow_speed, k * step_length) >= top_speed)
                break;
        }
        if (left && right)
            cuts.emplace_back(0.5 * length);
    };
    if (left)
        add_cuts(prev_speed, false);
    if (right)
        add_cuts(next_speed, true);
    std::sort(cuts.begin(), cuts.end());

    std::vector<ProcessedPoint> out;
    std::vector<double>         out_station;
    out.reserve(points.size() + cuts.size());
    size_t cut = 0;
    for (size_t i = 0; i < points.size(); ++ i) {
        out.emplace_back(points[i]);
        out_station.emplace_back(station[i]);
        if (i + 1 == points.size())
            break;
        for (; cut < cuts.size() && cuts[cut] < station[i + 1] - 1e-4; ++ cut) {
            if (cuts[cut] <= out_station.back() + 1e-4)
                continue;
            const double   t = (cuts[cut] - station[i]) / (station[i + 1] - station[i]);
            ProcessedPoint point = points[i];
            point.p = (points[i].p.cast<double>() + t * (points[i + 1].p - points[i].p).cast<double>()).cast<coord_t>();
            out.emplace_back(point);
            out_station.emplace_back(cuts[cut]);
        }
    }
    bool changed = false;
    for (size_t i = 0; i + 1 < out.size(); ++ i) {
        const double begin = out_station[i];
        const double end   = out_station[i + 1];
        double       speed = out[i].speed;
        if (left && begin < max_length - 1e-4)
            // The step ends this far from the slow wall before the path.
            speed = std::min(speed, limit(prev_speed, std::ceil(end / step_length - 1e-3) * step_length));
        if (right && length - end < max_length - 1e-4)
            // The step starts this far from the slow wall after the path.
            speed = std::min(speed, limit(next_speed, std::ceil((length - begin) / step_length - 1e-3) * step_length));
        if (speed < out[i].speed - 1e-3) {
            out[i].speed = float(speed);
            changed = true;
        }
    }
    if (changed)
        points = std::move(out);
    return changed;
}

// The mark in ExtrusionPath::overhang_degree for a fully overhanging wall that is not a straight line. Nothing else
// sets overhang_degree, so any value other than its default of 0 works.
static constexpr double FULLY_OVERHANGING_CURVE = 5.;

// Marks the fully overhanging walls that overhang_totally_speed applies to: an overhang that is not a straight line.
// A straight one is the edge of a bridge, held at both ends like the bridge, so it keeps the bridge speed. Touching
// overhang walls are one overhang, as the seam and the start of an Arachne loop cut an overhang in two, and either half
// can be straight. A loop that overhangs all the way round is never straight.
static void mark_fully_overhanging_curves(ExtrusionPaths &paths, bool closed)
{
    const size_t count = paths.size();
    const auto   overhang = [&paths](size_t idx) { return paths[idx].role() == erOverhangPerimeter && !paths[idx].polyline.points.empty(); };
    // Whether the path at idx carries on the overhang of the path before it.
    const auto continues = [&paths, &overhang, count](size_t idx) {
        const size_t prev = (idx + count - 1) % count;
        return overhang(idx) && overhang(prev) &&
               (paths[idx].polyline.first_point() - paths[prev].polyline.last_point()).cast<double>().norm() <= SCALED_EPSILON;
    };
    if (count == 0 || std::none_of(paths.begin(), paths.end(), [](const ExtrusionPath &path) {
            return path.role() == erOverhangPerimeter && !path.polyline.points.empty();
        }))
        return;
    // Start at a path that does not carry on an overhang, so that an overhang over the end of a loop is one run.
    size_t start = 0;
    if (closed) {
        while (start < count && continues(start))
            ++start;
        if (start == count) {
            for (ExtrusionPath &path : paths)
                path.overhang_degree = FULLY_OVERHANGING_CURVE;
            return;
        }
    }
    for (size_t done = 0; done < count;) {
        const size_t first = (start + done) % count;
        size_t       run   = 1;
        if (overhang(first)) {
            double length = paths[first].polyline.length();
            for (; done + run < count && continues((start + done + run) % count); ++run)
                length += paths[(start + done + run) % count].polyline.length();
            const ExtrusionPath &last  = paths[(start + done + run - 1) % count];
            const double         chord = (last.polyline.last_point() - paths[first].polyline.first_point()).cast<double>().norm();
            if (chord + SCALED_EPSILON < length)
                for (size_t idx = 0; idx < run; ++idx)
                    paths[(start + done + idx) % count].overhang_degree = FULLY_OVERHANGING_CURVE;
        }
        done += run;
    }
}

double GCode::fully_overhanging_wall_speed(double ref_speed) const
{
    double totally_speed = std::min(NOZZLE_CONFIG(overhang_totally_speed).get_abs_value(ref_speed), ref_speed);
    if (totally_speed > 0. && NOZZLE_CONFIG(slowdown_for_curled_perimeters)) {
        // A 75-87% speed of 0 is the wall speed, as in the overhang slow down below.
        const double curled_speed = NOZZLE_CONFIG(overhang_4_4_speed).get_abs_value(ref_speed);
        totally_speed             = std::min(totally_speed, curled_speed < 0.5 ? ref_speed : curled_speed);
    }
    return totally_speed;
}

std::string GCode::extrude_loop(const ExtrusionLoop&                       loop_ref,
                                const std::string&                         description,
                                double                                     speed,
                                const std::vector<const ExtrusionEntity*>& region_perimeters,
                                const Point*                               start_point,
                                const WipeInwardSupport*                   wipe_support)
{
    // get a copy; don't modify the orientation of the original loop object otherwise
    // next copies (if any) would not detect the correct orientation
    ExtrusionLoop loop = loop_ref;
    // Before the seam splits an overhang.
    mark_fully_overhanging_curves(loop.paths, true);

    bool is_hole = (loop.loop_role() & elrHole) == elrHole;

    if ((m_config.spiral_mode || m_spiral_vase_layer) && !is_hole) {
        // if spiral vase, we have to ensure that all contour are in the same orientation.
        if (m_config.wall_direction == WallDirection::CounterClockwise)
            loop.make_counter_clockwise();
        else
            loop.make_clockwise();
    }
    //if (loop.loop_role() == elrSkirt && (this->m_layer->id() % 2 == 1))
    //    loop.reverse();

    // find the point of the loop that is closest to the current extruder position
    // or randomize if requested;
    // or, if `start_point` is specified, start the loop at point closest to it
    Point last_pos = start_point ? *start_point :
        (m_spiral_vase_layer && !m_config.spiral_mode && m_range_spiral_vase_loop_end_valid ?
             m_range_spiral_vase_loop_end :
             this->last_pos());
    float seam_overhang = std::numeric_limits<float>::lowest();
    if (!m_config.spiral_mode && !m_spiral_vase_layer && description == "perimeter") {
        assert(m_layer != nullptr);
        const auto wall = std::find(region_perimeters.begin(), region_perimeters.end(), &loop_ref);
        const auto *next_loop = region_perimeters.end() - wall > 1 ? dynamic_cast<const ExtrusionLoop *>(*(wall + 1)) : nullptr;
        m_seam_placer.place_seam(m_layer, loop, last_pos, seam_overhang, m_placed_outer_walls, next_loop);
    } else
        loop.split_at(last_pos, false);

    const auto seam_scarf_type = m_config.seam_slope_type.value;
    // Belt printers never get a scarf joint. The scarf starts one layer height
    // below the layer, which on a tilted belt is a step backwards along the belt
    // axis into the previous layer's wall at the seam (0.28 mm at 45 degrees per
    // 0.2 mm layer); with an aligned seam that ram repeats at the same spot on
    // every layer and knocks the part loose.
    bool enable_seam_slope = ((seam_scarf_type == SeamScarfType::External && !is_hole) || seam_scarf_type == SeamScarfType::All) &&
        !m_config.spiral_mode && !m_spiral_vase_layer && !m_config.belt_printer.value &&
        (loop.role() == erExternalPerimeter || (loop.role() == erPerimeter && m_config.seam_slope_inner_walls)) &&
        layer_id() > 0;
    // Multi-diameter: the nozzle mapped to the filament printing this loop.
    const bool multi_diameter  = m_config.multi_nozzle_diameter_mode.value;
    const auto nozzle_diameter = multi_diameter ?
        double(nozzle_diameter_for_filament(m_config, (unsigned int) m_writer.filament()->id() + 1)) : EXTRUDER_CONFIG(nozzle_diameter);
    if (enable_seam_slope && m_config.seam_slope_conditional.value) {
        enable_seam_slope = loop.is_smooth(m_config.scarf_angle_threshold.value * M_PI / 180., nozzle_diameter);
    }

    if (enable_seam_slope && m_config.seam_slope_conditional.value && m_config.scarf_overhang_threshold.value > 0.0f) {
        const ConfigOptionFloatOrPercent &_line_width_opt = loop.role() == erExternalPerimeter ? m_config.outer_wall_line_width : m_config.inner_wall_line_width;
        const auto _line_width = multi_diameter ?
            Flow::extrusion_width_for_nozzle(_line_width_opt, float(primary_nozzle_diameter(m_config)), float(nozzle_diameter), true) :
            _line_width_opt.get_abs_value(nozzle_diameter);
        enable_seam_slope      = seam_overhang < m_config.scarf_overhang_threshold.value * 0.01f * _line_width;
    }

    // clip the path to avoid the extruder to get exactly on the first point of the loop;
    // if polyline was shorter than the clipping distance we'd get a null polyline, so
    // we discard it in that case
    const double seam_gap = scale_(m_config.seam_gap.get_abs_value(nozzle_diameter));
    const bool seam_gap_applied = enable_seam_slope || m_enable_loop_clipping;
    const double seam_gap_distance_mm = seam_gap_applied ? unscale_(seam_gap) : 0.0;
    double seam_scarf_distance_mm = 0.0;
    const double clip_length = m_enable_loop_clipping && !enable_seam_slope ? seam_gap : 0;

    // get paths
    ExtrusionPaths paths;
    loop.clip_end(clip_length, &paths);
    if (paths.empty()) return "";

    // SoftFever: check loop lenght for small perimeter. 
    const bool is_small_perimeter = speed == -1 && loop.length() <= SMALL_PERIMETER_LENGTH(NOZZLE_CONFIG(small_perimeter_threshold));

    // extrude along the path
    std::string gcode;
    
    // Orca:
    // Port of "wipe inside before extruding an external perimeter" feature from super slicer
    // If region perimeters size not greater than or equal to 2, then skip the wipe inside move as we will extrude in mid air
    // as no neighbouring perimeter exists. If an internal perimeter exists, we should find 2 perimeters touching the de-retraction point
    // 1 - the currently printed external perimeter and 2 - the neighbouring internal perimeter.
    if (m_config.wipe_before_external_loop.value && !paths.empty() && paths.front().size() > 1 && paths.back().size() > 1 && paths.front().role() == erExternalPerimeter && region_perimeters.size() > 1) {
        const bool is_full_loop_ccw = loop.polygon().is_counter_clockwise();
        bool is_hole_loop = (loop.loop_role() & ExtrusionLoopRole::elrHole) != 0;
        const double nozzle_diam = nozzle_diameter;

        // note: previous & next are inverted to extrude "in the opposite direction, and we are "rewinding"
        Point previous_point = Point(paths.front().polyline.points[1].x(), paths.front().polyline.points[1].y());
        Point current_point = Point(paths.front().polyline.points.front().x(), paths.front().polyline.points.front().y());
        Point next_point = Point(paths.back().polyline.points.back().x(), paths.back().polyline.points.back().y());

        // can happen if seam_gap is null
        if (next_point == current_point) {
            const Point3 &p3 = paths.back().polyline.points[paths.back().polyline.points.size() - 2];
            next_point = Point(p3.x(), p3.y());
        }

        Point a = next_point;  // second point
        Point b = previous_point;  // second to last point
        if ((is_hole_loop ? !is_full_loop_ccw : is_full_loop_ccw)) {
            // swap points
            std::swap(a, b);
        }

        double angle = current_point.ccw_angle(a, b) / 3;

        // turn outwards if contour, turn inwwards if hole
        if (is_hole_loop ? !is_full_loop_ccw : is_full_loop_ccw) angle *= -1;

        Vec2d current_pos = current_point.cast<double>();
        Vec2d next_pos = next_point.cast<double>();
        Vec2d vec_dist = next_pos - current_pos;
        double vec_norm = vec_dist.norm();
        // Offset distance is the minimum between half the nozzle diameter or half the line width for the upcomming perimeter
        // This is to mimimize potential instances where the de-retraction is performed on top of a neighbouring
        // thin perimeter due to arachne reducing line width.
        coordf_t dist = std::min(scaled(nozzle_diam) * 0.5, scaled(paths.front().width) * 0.5);

        // FIXME Hiding the seams will not work nicely for very densely discretized contours!
        Point pt = (current_pos + vec_dist * (2 * dist / vec_norm)).cast<coord_t>();
        pt.rotate(angle, current_point);
        pt = (current_pos + vec_dist * (2 * dist / vec_norm)).cast<coord_t>();
        pt.rotate(angle, current_point);
        
        // Search region perimeters for lines that are touching the de-retraction point.
        // If an internal perimeter exists, we should find 2 perimeters touching the de-retraction point
        // 1: the currently printed external perimeter and 2: the neighbouring internal perimeter.
        int discoveredTouchingLines = 0;
        for (const ExtrusionEntity* ee : region_perimeters){
            auto potential_touching_line = ee->as_polyline();
            AABBTreeLines::LinesDistancer<Line> potential_touching_line_distancer{potential_touching_line.lines()};
            auto touching_line = potential_touching_line_distancer.all_lines_in_radius(pt, scale_(nozzle_diam));
            if(touching_line.size()){
                discoveredTouchingLines ++;
                if(discoveredTouchingLines > 1) break; // found 2 touching lines. End the search early.
            }
        }
        // found 2 perimeters touching the de-retraction point. Its safe to deretract as the point will be
        // inside the model
        if(discoveredTouchingLines > 1){
            // use extrude instead of travel_to_xy to trigger the unretract
            ExtrusionPath fake_path_wipe(Polyline3(Points3{Point3(pt), Point3(current_point)}), paths.front());
            fake_path_wipe.set_force_no_extrusion(true);
            fake_path_wipe.mm3_per_mm = 0;
            //fake_path_wipe.set_extrusion_role(erExternalPerimeter);
            gcode += extrude_path(fake_path_wipe, "move inwards before retraction/seam", speed);
        }
    }


    const auto speed_for_path = [this, speed, is_small_perimeter](const ExtrusionPath& path) {
        // don't apply small perimeter setting for overhangs/bridges/non-perimeters
        if (!is_small_perimeter || is_bridge(path.role()) || !is_perimeter(path.role()))
            return speed;
        // The outer wall speed depends on the path's flow with volumetric speeds.
        const double outer_wall_speed = FEATURE_SPEED(outer_wall, extrusion_mm3_per_mm(path, this->on_first_layer(path_slicing_point(path))));
        const FloatOrPercent &small_perimeter_speed = NOZZLE_CONFIG(small_perimeter_speed);
        const double small_peri_speed = small_perimeter_speed.value == 0 ? outer_wall_speed * 0.5 :
                                                                           small_perimeter_speed.get_abs_value(outer_wall_speed);
        return small_peri_speed > 0 ? small_peri_speed : speed;
    };

    
    //Orca: Adaptive PA: calculate average mm3_per_mm value over the length of the loop.
    //This is used for adaptive PA
    m_multi_flow_segment_path_pa_set = false; // always emit PA on the first path of the loop
    m_multi_flow_segment_path_average_mm3_per_mm = 0;
    double weighted_sum_mm3_per_mm = 0.0;
    double total_multipath_length = 0.0;
    for (const ExtrusionPath& path : paths) {
        if(!path.is_force_no_extrusion()){
            double path_length = unscale<double>(path.length()); //path length in mm
            weighted_sum_mm3_per_mm += path.mm3_per_mm * path_length;
            total_multipath_length += path_length;
        }
    }
    if (total_multipath_length > 0.0)
        m_multi_flow_segment_path_average_mm3_per_mm = weighted_sum_mm3_per_mm / total_multipath_length;
    // Orca: end of multipath average mm3_per_mm value calculation
    
    // Orca: the G-code labels the overhanging part of any wall "Overhang wall", so the preview cannot
    // tell an outer wall that starts on an overhang from an inner one. Only outer walls need the tag.
    m_outer_overhang_tag_pending = description == "perimeter" && !m_config.spiral_mode &&
                                   paths.front().role() == erOverhangPerimeter && is_outer_wall(loop_ref);

    if (!enable_seam_slope) {
        // Rack printers smooth the speed of a wall next to an overhang wall as Bambu Studio 2.9.2, see
        // rack_smooth_speed_transition(). The speed of the overhang wall is the one _extrude() gives it.
        // The pressure equalizer handles these transitions when enabled, respecting its external-only setting.
        const bool rack_smooth_speed = !m_pressure_equalizer && m_config.handle_hotend_as_extruder.value && ! m_config.spiral_mode && speed == -1 &&
                                       NOZZLE_CONFIG(enable_overhang_speed);
        auto rack_overhang_wall_speed = [this](const ExtrusionPath &overhang) {
            double wall_speed = 0.;
            if (overhang.overhang_degree == FULLY_OVERHANGING_CURVE) {
                const double mm3_per_mm = extrusion_mm3_per_mm(overhang, this->on_first_layer(path_slicing_point(overhang)));
                double       ref_speed  = FEATURE_SPEED(inner_wall, mm3_per_mm);
                const double limit      = volumetric_speed_limit(overhang.role());
                if (limit > 0. && overhang.mm3_per_mm > 0.)
                    ref_speed = ref_speed > 0. ? std::min(ref_speed, limit / overhang.mm3_per_mm) : limit / overhang.mm3_per_mm;
                wall_speed = fully_overhanging_wall_speed(ref_speed);
            }
            if (wall_speed == 0.)
                wall_speed = FEATURE_SPEED(bridge, overhang.mm3_per_mm);
            const double max_volumetric_speed = FILAMENT_CONFIG(filament_max_volumetric_speed);
            if (max_volumetric_speed > 0. && overhang.mm3_per_mm > 0.)
                wall_speed = std::min(wall_speed, max_volumetric_speed / overhang.mm3_per_mm);
            return wall_speed;
        };
        for (const ExtrusionPath& path : paths) {
            m_rack_smooth_prev_speed = m_rack_smooth_next_speed = 0.;
            if (rack_smooth_speed && (path.role() == erPerimeter || path.role() == erExternalPerimeter)) {
                const size_t path_idx = &path - paths.data();
                if (path_idx > 0 && paths[path_idx - 1].role() == erOverhangPerimeter)
                    m_rack_smooth_prev_speed = rack_overhang_wall_speed(paths[path_idx - 1]);
                if (path_idx + 1 < paths.size() && paths[path_idx + 1].role() == erOverhangPerimeter)
                    m_rack_smooth_next_speed = rack_overhang_wall_speed(paths[path_idx + 1]);
            }
            gcode += this->_extrude(path, description, speed_for_path(path));
            m_rack_smooth_prev_speed = m_rack_smooth_next_speed = 0.;
            // Orca: Adaptive PA - dont adapt PA after the first multipath extrusion is completed
            // as we have already set the PA value to the average flow over the totality of the path
            // in the first extrude move
            // TODO: testing is needed with slope seams and adaptive PA.
            m_multi_flow_segment_path_pa_set = true;
        }
        if (m_spiral_vase_layer && !m_config.spiral_mode && !paths.empty()) {
            m_range_spiral_vase_loop_end       = paths.front().first_point();
            m_range_spiral_vase_loop_end_valid = true;
        }
    } else {
        // Create seam slope
        double start_slope_ratio;
        if (m_config.seam_slope_start_height.percent) {
            start_slope_ratio = m_config.seam_slope_start_height.value / 100.;
        } else {
            // Get the ratio against current layer height
            double h = paths.front().height;
            start_slope_ratio = m_config.seam_slope_start_height.value / h;
        }
        if (start_slope_ratio >= 1)
            start_slope_ratio = 0.99;

        double loop_length = 0.;
        for (const auto & path : paths) {
            loop_length += unscale_(path.length());
        }

        const bool   slope_entire_loop        = m_config.seam_slope_entire_loop;
        const double slope_min_length         = slope_entire_loop ? loop_length : std::min(m_config.seam_slope_min_length.value, loop_length);
        const int    slope_steps              = m_config.seam_slope_steps;
        const double slope_max_segment_length = scale_(slope_min_length / slope_steps);
        seam_scarf_distance_mm = slope_min_length;

        // Calculate the sloped loop
        ExtrusionLoopSloped new_loop(paths, seam_gap, slope_min_length, slope_max_segment_length, start_slope_ratio, loop.loop_role());
        new_loop.clip_slope(seam_gap);

        // Then extrude it
        for (const ExtrusionPath* path : new_loop.get_all_paths()) {
            gcode += this->_extrude(*path, description, speed_for_path(*path));
            // Orca: Adaptive PA - dont adapt PA after the first pultipath extrusion is completed
            // as we have already set the PA value to the average flow over the totality of the path
            // in the first extrude move
            m_multi_flow_segment_path_pa_set = true;
        }

        // Fix path for wipe
        if (!new_loop.ends.empty()) {
            paths.clear();
            // The start slope part is ignored as it overlaps with the end part
            paths.reserve(new_loop.paths.size() + new_loop.ends.size());
            paths.insert(paths.end(), new_loop.paths.begin(), new_loop.paths.end());
            paths.insert(paths.end(), new_loop.ends.begin(), new_loop.ends.end());
        }
    }

    if (description == "perimeter") {
        m_processor.result().print_statistics.total_seam_gap_distance += static_cast<float>(seam_gap_distance_mm);
        m_processor.result().print_statistics.total_seam_scarf_distance += static_cast<float>(seam_scarf_distance_mm);
    }

    // Orca: share the post-extrusion nozzle position between wipe_inward and wipe_on_loops.
    const bool is_ccw = loop.is_counter_clockwise();

    std::optional<Point> wipe_on_loops_dest;
    if (m_config.wipe_on_loops.value && paths.back().role() == erExternalPerimeter &&
        m_layer != nullptr && m_config.wall_loops.value > 1 && paths.front().size() >= 2 &&
        paths.back().polyline.points.size() >= 2)
        wipe_on_loops_dest = wipe_on_loops_destination(paths, scale_(nozzle_diameter), is_ccw, is_hole);

    // Orca: store loop paths in print order because inward offsets use this orientation.
    if (m_wipe.enable && FILAMENT_CONFIG(wipe)) {
        m_wipe.update_path(paths);

        // A loop's role is its first path's role. An overhanging start must
        // not hide ordinary external-wall segments elsewhere in the loop.
        const auto external_path = std::find_if(paths.begin(), paths.end(),
            [](const ExtrusionPath &path) { return is_external_perimeter(path.role()); });
        // Orca: loop wipe paths retain print direction. Their material side is
        // therefore left for CCW contours and right for CW contours, with the
        // result inverted for holes. Only external perimeters are eligible.
        // Calibration overrides are applied during extrusion, after the region
        // context was created. Check the effective setting again at execution.
        if (m_config.wipe_inward && m_config.wipe_inward_distance.value > 0. &&
            wipe_support != nullptr && !wipe_support->inner_lines.empty() &&
            external_path != paths.end() && m_wipe.path.points.size() >= 2) {
            // Orca: use the actual extrusion width of the external wall, not the config
            // value — outer_wall_line_width=0 (Auto) would make get_abs_value
            // return 0 and silently disable the feature, and Arachne may produce
            // a different width than the config default. An overhanging start
            // may have another width, so it does not set the offset.
            const double outer_wall_line_width = external_path->width;
            const double requested_offset = m_config.wipe_inward_distance.get_abs_value(outer_wall_line_width);
            // Outer/Inner and sandwich order print the adjacent inner wall after
            // this one. Only the outer bead's own inner half is available for wiping now.
            const double max_offset = outer_wall_line_width *
                (m_config.wall_sequence == WallSequence::InnerOuter ? 1. : 0.5);
            const double offset_dist = scale_(std::min(requested_offset, max_offset));
            if (offset_dist > SCALED_EPSILON) {
                const Point seam_start = paths.front().first_point();
                const Point seam_end   = paths.back().last_point();
                const Point wipe_start = wipe_on_loops_dest.value_or(seam_end);
                const double max_wipe_length = scale_(FILAMENT_CONFIG(wipe_distance));
                // Orca: Wipe::wipe() replaces points[0] with last_pos and executes
                // from points[1]. The helper preserves that sentinel and atomically
                // replaces the remaining points, or leaves the path untouched.
                // Orca: a configured wall count does not guarantee that Arachne
                // generated an adjacent wall for this particular loop. Inner walls
                // determine the material side; with Outer/Inner and sandwich order
                // they include walls printed later. Only printed walls validate
                // the executable wipe path.
                const double support_distance = scale_(std::max(nozzle_diameter, outer_wall_line_width));
                Polyline inward_path = m_wipe.path;
                if (offset_wipe_path_toward_support(
                        inward_path, seam_start, seam_end, wipe_start,
                        wipe_offset_direction(is_ccw, is_hole), offset_dist, max_wipe_length,
                        wipe_support->inner_lines, wipe_support->printed_lines,
                        m_wipe.path.lines(), support_distance)) {
                    // Only the stored geometry changes. Like the regular wipe, the path
                    // runs when travel planning retracts and is skipped on short travels.
                    m_wipe.path = std::move(inward_path);
                }
            }
        }
    }

    // Orca: make the configured inward move before leaving the loop.
    if (wipe_on_loops_dest) {
        gcode += m_writer.extrude_to_xy(
            this->point_to_gcode(*wipe_on_loops_dest), 0, "move inwards before travel", true);
        this->set_last_pos(*wipe_on_loops_dest);
    }

    return gcode;
}

std::string GCode::extrude_multi_path(const ExtrusionMultiPath& multipath, const std::string& description, double speed)
{
    // extrude along the path
    std::string gcode;

    //Orca: calculate multipath average mm3_per_mm value over the length of the path.
    //This is used for adaptive PA
    m_multi_flow_segment_path_pa_set = false; // always emit PA on the first path of the multi-path
    m_multi_flow_segment_path_average_mm3_per_mm = 0;
    double weighted_sum_mm3_per_mm = 0.0;
    double total_multipath_length = 0.0;
    for (const ExtrusionPath& path : multipath.paths) {
        if(!path.is_force_no_extrusion()){
            double path_length = unscale<double>(path.length()); //path length in mm
            weighted_sum_mm3_per_mm += path.mm3_per_mm * path_length;
            total_multipath_length += path_length;
        }
    }
    if (total_multipath_length > 0.0)
        m_multi_flow_segment_path_average_mm3_per_mm = weighted_sum_mm3_per_mm / total_multipath_length;
    // Orca: end of multipath average mm3_per_mm value calculation

    // Only a multipath with an overhang wall needs the copy for its marks.
    ExtrusionPaths marked;
    if (std::any_of(multipath.paths.begin(), multipath.paths.end(), [](const ExtrusionPath &path) { return path.role() == erOverhangPerimeter; })) {
        marked = multipath.paths;
        mark_fully_overhanging_curves(marked, false);
    }
    for (const ExtrusionPath &path : marked.empty() ? multipath.paths : marked){
        gcode += this->_extrude(path, description, speed);
        // Orca: Adaptive PA - dont adapt PA after the first pultipath extrusion is completed
        // as we have already set the PA value to the average flow over the totality of the path
        // in the first extrude move.
        m_multi_flow_segment_path_pa_set = true;
    }

    // Orca: multipath wipes retrace the extrusion in reverse order.
    if (m_wipe.enable && FILAMENT_CONFIG(wipe))
        m_wipe.update_path(multipath.paths, true);

    return gcode;
}

std::string GCode::extrude_entity(const ExtrusionEntity&                     entity,
                                  const std::string&                         description,
                                  double                                     speed,
                                  const std::vector<const ExtrusionEntity*>& region_perimeters,
                                  const WipeInwardSupport*                   wipe_support)
{
    if (const ExtrusionPath* path = dynamic_cast<const ExtrusionPath*>(&entity))
        return this->extrude_path(*path, description, speed);
    else if (const ExtrusionMultiPath* multipath = dynamic_cast<const ExtrusionMultiPath*>(&entity))
        return this->extrude_multi_path(*multipath, description, speed);
    else if (const ExtrusionLoop* loop = dynamic_cast<const ExtrusionLoop*>(&entity))
        return this->extrude_loop(*loop, description, speed, region_perimeters, nullptr, wipe_support);
    else
        throw Slic3r::InvalidArgument("Invalid argument supplied to extrude()");
    return "";
}

std::string GCode::extrude_path(const ExtrusionPath& path, const std::string& description, double speed)
{
    // Orca: Reset average multipath flow as this is a single line, single extrude volumetric speed path
    m_multi_flow_segment_path_pa_set = false;
    m_multi_flow_segment_path_average_mm3_per_mm = 0;
    //    description += ExtrusionEntity::role_to_string(path.role());
    std::string gcode;
    if (path.role() == erOverhangPerimeter) {
        ExtrusionPaths marked{path};
        mark_fully_overhanging_curves(marked, false);
        gcode = this->_extrude(marked.front(), description, speed);
    } else
        gcode = this->_extrude(path, description, speed);
    if (m_wipe.enable && FILAMENT_CONFIG(wipe)) {
        m_wipe.reset_path();
        m_wipe.path = path.polyline.to_polyline();
        if (is_tree(this->config().support_type) && is_support(path.role())) {
            if ((m_wipe.path.first_point() - m_wipe.path.last_point()).cast<double>().norm() > scale_(0.2)) {
                double min_dist = scale_(0.2);
                int    i        = 0;
                for (; i < path.polyline.points.size(); i++) {
                    double dist = (path.polyline.points[i] - path.last_point3()).cast<double>().norm();
                    if (dist < min_dist) min_dist = dist;
                    if (min_dist < scale_(0.2) && dist > min_dist) break;
                }
                m_wipe.path = Polyline3(Points3(path.polyline.points.begin() + i - 1, path.polyline.points.end())).to_polyline();
            }
        } else
            m_wipe.path.reverse();
    }

    return gcode;
}

// Orca: overhanging segments share one role on every wall, so the wall index decides where it is set.
// Without it (classic thin walls, extra perimeters on overhangs) an external path decides. Unlike
// !is_inner_wall(), extra perimeters are not an outer wall, and every path counts, not just the first.
static bool is_outer_wall(const ExtrusionEntity &wall)
{
    if (wall.inset_idx >= 0)
        return wall.inset_idx == 0;
    const ExtrusionPaths *paths = nullptr;
    if (const auto *loop = dynamic_cast<const ExtrusionLoop *>(&wall))
        paths = &loop->paths;
    else if (const auto *multipath = dynamic_cast<const ExtrusionMultiPath *>(&wall))
        paths = &multipath->paths;
    if (paths == nullptr)
        return wall.role() == erExternalPerimeter;
    return std::any_of(paths->begin(), paths->end(), [](const ExtrusionPath &path) { return path.role() == erExternalPerimeter; });
}

// Extrude perimeters: Decide where to put seams (hide or align seams).
std::string GCode::extrude_perimeters(const Print &print, const std::vector<ObjectByExtruder::Island::Region> &by_region, bool is_first_layer, bool is_infill_first, bool unsupported_loops_only)
{
    m_placed_outer_walls.clear();
    std::string gcode;
    for (const ObjectByExtruder::Island::Region &region : by_region)
        if (! region.perimeters.empty()) {
            m_config.apply(print.get_print_region(&region - &by_region.front()).config());
            // BBS: walls first on the first layer for bed adhesion, unless the user asks otherwise
            const bool should_print = is_first_layer && !m_config.first_layer_infill_first ? !is_infill_first
                : (m_config.is_infill_first == is_infill_first);
            if (!should_print) continue;

            // Build the printed prefix once in emission order, scoped to this
            // region. Disabled or zero-length wipes need no support geometry.
            std::optional<WipeInwardSupport> wipe_support;
            if (m_wipe.enable && FILAMENT_CONFIG(wipe) && m_config.wipe_inward &&
                m_config.wipe_inward_distance.value > 0. &&
                scale_(FILAMENT_CONFIG(wipe_distance)) > SCALED_EPSILON)
                wipe_support.emplace();

            // Outer/Inner and sandwich order print the adjacent inner wall after the
            // external wall. Its geometry still identifies the inward side and whether
            // the external wall has a neighbour, while the half-width limit in
            // extrude_loop() keeps the wipe on the outer bead.
            if (wipe_support && m_config.wall_sequence != WallSequence::InnerOuter) {
                WipeInwardSupport all_walls;
                for (const ExtrusionEntity* ee : region.perimeters)
                    all_walls.append(*ee);
                wipe_support->inner_lines = std::move(all_walls.inner_lines);
                wipe_support->inner_lines_complete = true;
            }

            // ORCA: loops flagged as extruded in mid air, out of reach of the layer below, are held back
            // for a second pass after the infill that anchors them. Infill already precedes infill first walls.
            const bool defer_unsupported = !is_infill_first;
            auto waits_for_infill = [](const ExtrusionEntity *ee) {
                return ee->is_loop() && static_cast<const ExtrusionLoop *>(ee)->print_after_infill;
            };

            // The deferred pass runs after the infill, so the loops the first pass emitted are
            // already down and belong in the prefix an inward wipe may land on.
            if (wipe_support && defer_unsupported && unsupported_loops_only)
                for (const ExtrusionEntity* ee : region.perimeters)
                    if (!waits_for_infill(ee))
                        wipe_support->append(*ee);

            for (const ExtrusionEntity* ee : region.perimeters) {
                if (defer_unsupported && waits_for_infill(ee) != unsupported_loops_only)
                    continue;
                const size_t size_before = gcode.size();
                gcode += this->extrude_entity(*ee, "perimeter", -1., region.perimeters,
                                             wipe_support ? &*wipe_support : nullptr);
                // Orca: set once the whole wall is down, so a gap between its paths is not a travel off it.
                // A loop shorter than the seam gap prints nothing and leaves the flag alone. m_config still
                // holds the wall's own region and the calibration overrides.
                if (gcode.size() != size_before)
                    // Rack printers follow Bambu Studio 2.9.2, which knows no such rule: a travel shorter than
                    // retraction_minimum_travel never retracts, also off an outer wall. In its two-wall "spiral vase"
                    // of the multi-diameter mode that is every layer change: 6 retractions on a 20 mm cube, not 105.
                    m_retract_after_last_path = m_config.retract_after_outer_wall.value && ! m_config.handle_hotend_as_extruder.value &&
                                                is_outer_wall(*ee);
                if (wipe_support)
                    wipe_support->append(*ee);
            }
        }
    return gcode;
}

// Chain the paths hierarchically by a greedy algorithm to minimize a travel distance.
// Orca: waves selects the fills to print before the walls, which are left out otherwise.
std::string GCode::extrude_infill(const Print &print, const std::vector<ObjectByExtruder::Island::Region> &by_region, bool ironing, bool waves)
{
    std::string                                   gcode;
    std::vector<const ExtrusionEntity*>           extrusions;
    std::vector<std::unique_ptr<ExtrusionEntity>> reversed;
    const char*                                   extrusion_name = ironing ? "ironing" : "infill";
    // Orca: waves print at a share of the external bridge speed, also with volumetric speeds.
    auto wave_speed = [this](const ExtrusionEntity &entity) {
        const ExtrusionPath *path = dynamic_cast<const ExtrusionPath*>(&entity);
        return path == nullptr ? -1. : NOZZLE_CONFIG(wave_bridge_speed).get_abs_value(FEATURE_SPEED(bridge, this->extrusion_mm3_per_mm(*path, false)));
    };
    for (const ObjectByExtruder::Island::Region &region : by_region)
        if (! region.infills.empty()) {
            extrusions.clear();
            extrusions.reserve(region.infills.size());
            for (const ExtrusionEntity *ee : region.infills)
                if ((ee->role() == erIroning) == ironing &&
                    (ee->is_collection() && static_cast<const ExtrusionEntityCollection*>(ee)->print_before_walls) == waves)
                    extrusions.emplace_back(ee);
            if (! extrusions.empty()) {
                m_config.apply(print.get_print_region(&region - &by_region.front()).config());
                reversed.clear();
                chain_and_reorder_extrusion_entities(extrusions, m_last_pos.to_point(), reversed);
                // The reversed copies are in chain order.
                auto next_reversed = reversed.begin();
                for (const ExtrusionEntity *fill : extrusions) {
                    ExtrusionEntity *own_copy = next_reversed != reversed.end() && next_reversed->get() == fill ? (next_reversed++)->get() : nullptr;
                    auto *eec = dynamic_cast<const ExtrusionEntityCollection*>(fill);
                    if (eec) {
                        // A reversed copy is owned here and can be moved from.
                        ExtrusionEntityCollection chained = own_copy ? std::move(static_cast<ExtrusionEntityCollection&>(*own_copy)) : ExtrusionEntityCollection(*eec);
                        if (!chained.no_sort)
                            chain_and_reorder_extrusion_entities(chained.entities, m_last_pos.to_point());
                        for (ExtrusionEntity *ee : chained.entities) {
                            gcode += this->extrude_entity(*ee, extrusion_name, waves ? wave_speed(*ee) : -1.);
                            // Orca: a wipe would drag the nozzle back along a soft line that hangs in the air, after each line of a
                            // bridge printed in a fixed order.
                            if (ee->role() == erBridgeInfill && ! ee->can_reverse())
                                m_wipe.reset_path();
                        }
                    } else
                        gcode += this->extrude_entity(*fill, extrusion_name);
                }
            }
        }
    return gcode;
}

std::string GCode::extrude_support(const ExtrusionEntityCollection &support_fills, const ExtrusionRole support_extrusion_role)
{
    static constexpr const char* support_label            = "support material";
    static constexpr const char* support_interface_label  = "support material interface";
    static constexpr const char* support_transition_label = "support transition";
    static constexpr const char* support_ironing_label    = "support ironing";

    // Not static: it captures `this` by reference.
    const auto speed_for_path = [&](double length, ExtrusionRole role, const ExtrusionPath *first_path, double default_speed = -1.0) {
        if (!is_support(role) || length > SMALL_PERIMETER_LENGTH(NOZZLE_CONFIG(small_support_perimeter_threshold)))
            return default_speed;

        double small_perimeter_speed = -1.0;

        // The support speeds depend on the paths' flow with volumetric speeds.
        const double mm3_per_mm = first_path ? extrusion_mm3_per_mm(*first_path, this->on_first_layer(path_slicing_point(*first_path))) : 0.;
        const auto base_speed = (role == erSupportMaterialInterface) 
            ? FEATURE_SPEED(support_interface, mm3_per_mm) : FEATURE_SPEED(support, mm3_per_mm);

        if (NOZZLE_CONFIG(small_support_perimeter_speed).value == 0)
            small_perimeter_speed = base_speed * 0.5;
        else
            small_perimeter_speed = NOZZLE_CONFIG(small_support_perimeter_speed).get_abs_value(base_speed);

        return small_perimeter_speed > 0 ? small_perimeter_speed : default_speed;
    };

    // Supports are removed after printing and gain nothing from high precision G-code but a larger file, so they are
    // written with the standard precision, as the wipe tower is. Support ironing keeps it, as it smooths the surface
    // the object is printed on.
    const bool was_standard_precision = m_writer.force_standard_precision(support_extrusion_role != erIroning);
    ScopeGuard restore_precision([this, was_standard_precision] { m_writer.force_standard_precision(was_standard_precision); });

    std::string gcode;
    if (!support_fills.entities.empty()) {

        std::vector<const ExtrusionEntity*> extrusions;
        extrusions.reserve(support_fills.entities.size());
        for (const ExtrusionEntity* ee : support_fills.entities) {
            const auto role = ee->role();
            if ((role == support_extrusion_role) || (support_extrusion_role == erMixed && role != erIroning)) {
                extrusions.emplace_back(ee);
            }
        }
        if (extrusions.empty())
            return gcode;

        std::vector<std::unique_ptr<ExtrusionEntity>> reversed;
        //ORCA: Respect no_sort to preserve support base outline->fill order.
        if (!support_fills.no_sort)
            chain_and_reorder_extrusion_entities(extrusions, m_last_pos.to_point(), reversed);

        for (const ExtrusionEntity *ee : extrusions) {
            ExtrusionRole role = ee->role();
            assert(is_support(role) || role == erIroning);

            const char* label = (role == erSupportMaterial) ? support_label :
                ((role == erSupportMaterialInterface) ? support_interface_label : 
                ((role == erIroning) ? support_ironing_label : support_transition_label));

            const ExtrusionPath* path = dynamic_cast<const ExtrusionPath*>(ee);
            const ExtrusionMultiPath* multipath = dynamic_cast<const ExtrusionMultiPath*>(ee);
            const ExtrusionLoop* loop = dynamic_cast<const ExtrusionLoop*>(ee);
            const ExtrusionEntityCollection* collection = dynamic_cast<const ExtrusionEntityCollection*>(ee);

            if (path) {
                gcode += extrude_path(*path, label, speed_for_path(path->length(), role, path));
            }
            else if (multipath) {
                gcode += extrude_multi_path(*multipath, label, speed_for_path(multipath->length(), role,
                                                                              multipath->paths.empty() ? nullptr : &multipath->paths.front()));
            }
            else if (loop) {
                gcode += extrude_loop(*loop, label, speed_for_path(loop->length(), role, loop->paths.empty() ? nullptr : &loop->paths.front()));
            }
            else if (collection) {
                gcode += extrude_support(*collection, support_extrusion_role);
            }
            else {
                throw Slic3r::InvalidArgument("Unknown extrusion type");
            }
        }
    }
    return gcode;
}

bool GCode::GCodeOutputStream::is_error() const
{
    return ::ferror(this->f);
}

std::string GCode::GCodeOutputStream::last_error() const
{
    return m_write_errno == 0 ? std::string() : std::string(::strerror(m_write_errno));
}

void GCode::GCodeOutputStream::flush()
{
    // Cleared first, so a failure that sets no error code does not report an older one.
    errno = 0;
    if (::fflush(this->f) != 0 && m_write_errno == 0)
        m_write_errno = errno;
}

void GCode::GCodeOutputStream::close()
{
    if (this->f) {
        ::fclose(this->f);
        this->f = nullptr;
    }
}

void GCode::GCodeOutputStream::write(const char *what)
{
    if (what != nullptr) {
        this->write_to_file(what);
        //FIXME don't allocate a string, maybe process a batch of lines?
        m_processor.process_buffer(std::string(what));
    }
}

void GCode::GCodeOutputStream::write_estimated(const GCodeReader::ParsedBuffer &what, const std::vector<GCodeProcessor::ExtrusionMass> &masses)
{
    this->write_to_file(what.text().c_str());
    m_processor.add_masses(masses);
}

void GCode::GCodeOutputStream::write_to_file(const char *what)
{
    const size_t len = ::strlen(what);
    errno = 0;
    if (::fwrite(what, 1, len, this->f) != len && m_write_errno == 0)
        m_write_errno = errno;
}

void GCode::GCodeOutputStream::writeln(const std::string &what)
{
    if (! what.empty())
        this->write(what.back() == '\n' ? what : what + '\n');
}

void GCode::GCodeOutputStream::write_format(const char* format, ...)
{
    va_list args;
    va_start(args, format);

    int buflen;
    {
        va_list args2;
        va_copy(args2, args);
        buflen =
    #ifdef _MSC_VER
            ::_vscprintf(format, args2)
    #else
            ::vsnprintf(nullptr, 0, format, args2)
    #endif
            + 1;
        va_end(args2);
    }

    char buffer[1024];
    bool buffer_dynamic = buflen > 1024;
    char *bufptr = buffer_dynamic ? (char*)malloc(buflen) : buffer;
    int res = ::vsnprintf(bufptr, buflen, format, args);
    if (res > 0)
        this->write(bufptr);

    if (buffer_dynamic)
        free(bufptr);

    va_end(args);
}

bool GCode::_needSAFC(const ExtrusionPath &path)
{
    if (!m_small_area_infill_flow_compensator || !m_config.small_area_infill_flow_compensation.value)
        return false;

    static const InfillPattern supported_patterns[] = {
        InfillPattern::ipRectilinear,
        InfillPattern::ipAlignedRectilinear,
        InfillPattern::ipMonotonic,
        InfillPattern::ipMonotonicLine,
    };

    return std::any_of(std::begin(supported_patterns), std::end(supported_patterns), [&](const InfillPattern pattern) {
        return (this->on_first_layer() && this->config().bottom_surface_pattern == pattern) ||
               (path.role() == erSolidInfill && this->config().internal_solid_infill_pattern == pattern) ||
               (path.role() == erTopSolidInfill && this->config().top_surface_pattern == pattern);
    });
}

double GCode::calc_max_volumetric_speed(const double layer_height, const double line_width, const std::string co_str)
{
    std::vector<double> cs;
    std::stringstream   ss(co_str);
    std::string         token;

    while (std::getline(ss, token, ' ')) {
        try {
            cs.push_back(std::stod(token));
        } catch (...) {
            std::cerr << "Transformation failed: " << token << std::endl;
        }
    }
    if (cs.size() != 6 || std::all_of(cs.begin(), cs.end(), [](double v) { return v == 0; })) return std::numeric_limits<double>::max();

    const double x = layer_height;
    const double y = line_width;

    double res = cs[0] * x * x + cs[1] * y * y + cs[2] * x * y + cs[3] * x + cs[4] * y + cs[5];
    return res;
}

// ORCA: Overlap at or below which the overhang fan switches on; negative when it does not depend on overlap
// (Overhang_threshold_none cools every external perimeter).
static float overhang_fan_overlap_threshold(int overhang_fan_threshold)
{
    switch (overhang_fan_threshold) {
    case (int) Overhang_threshold_1_4: return 0.9f;
    case (int) Overhang_threshold_2_4: return 0.75f;
    case (int) Overhang_threshold_3_4: return 0.5f;
    case (int) Overhang_threshold_4_4: return 0.25f;
    case (int) Overhang_threshold_bridge: return 0.05f;
    default: return -1.f;
    }
}

static bool overhang_fan_active(float overlap, int overhang_fan_threshold, ExtrusionRole role)
{
    if (role == erOverhangPerimeter)
        return true;
    if (overhang_fan_threshold == Overhang_threshold_none)
        return is_external_perimeter(role);
    const float overlap_threshold = overhang_fan_overlap_threshold(overhang_fan_threshold);
    return overlap_threshold >= 0.f && overlap <= overlap_threshold;
}

Vec3d GCode::path_slicing_point(const ExtrusionPath &path) const
{
    return {unscale<double>(path.first_point().x()), unscale<double>(path.first_point().y()),
            m_layer ? m_layer->print_z : (m_belt_brim_z ? *m_belt_brim_z : 0.0)};
}

double GCode::extrusion_mm3_per_mm(const ExtrusionPath &path, bool on_first_layer) const
{
    const bool sloped = dynamic_cast<const ExtrusionPathSloped*>(&path) != nullptr;
    // Effective flow = Geometric volume * print flow ratio * filament flow ratio * role-based-flow-ratios
    double _mm3_per_mm = path.mm3_per_mm * this->config().print_flow_ratio;
    _mm3_per_mm *= FILAMENT_CONFIG(filament_flow_ratio);

    if (path.role() == erTopSolidInfill) {
        _mm3_per_mm *= NOZZLE_CONFIG(top_solid_infill_flow_ratio);
    } else if (path.role() == erBottomSurface) {
        _mm3_per_mm *= m_config.bottom_solid_infill_flow_ratio;
    } else if (path.role() == erInternalBridgeInfill) {
        _mm3_per_mm *= m_config.internal_bridge_flow;
    } else if (path.role() == erBrim) {
        _mm3_per_mm *= m_config.brim_flow_ratio;
    } else if (sloped) {
        _mm3_per_mm *= m_config.scarf_joint_flow_ratio;
    }

    if (m_config.set_other_flow_ratios) {
        if (path.role() == erExternalPerimeter) {
            _mm3_per_mm *= m_config.outer_wall_flow_ratio;
        } else if (path.role() == erPerimeter) {
            _mm3_per_mm *= m_config.inner_wall_flow_ratio;
        } else if (path.role() == erOverhangPerimeter) {
            _mm3_per_mm *= m_config.overhang_flow_ratio;
        } else if (path.role() == erInternalInfill) {
            _mm3_per_mm *= m_config.sparse_infill_flow_ratio;
        } else if (path.role() == erSolidInfill) {
            _mm3_per_mm *= m_config.internal_solid_infill_flow_ratio;
        } else if (path.role() == erGapFill) {
            _mm3_per_mm *= m_config.gap_fill_flow_ratio;
        } else if (path.role() == erSupportMaterial) { // Should this condition also cover erSupportTransition?
            _mm3_per_mm *= m_config.support_flow_ratio;
        } else if (path.role() == erSupportMaterialInterface) {
            _mm3_per_mm *= m_config.support_interface_flow_ratio;
        }

        // Additionally, adjust the value if we are on the first layer (except for brims and skirts)
        if (on_first_layer && (path.role() != erBrim && path.role() != erSkirt)) {
            _mm3_per_mm *= m_config.first_layer_flow_ratio;
        }
    }

    // Mixed-color sublayer: scale the flow down to the sub-layer's share of the layer height.
    if (m_sub_layer_flow_ratio > 0.0)
        _mm3_per_mm *= m_sub_layer_flow_ratio;
    return _mm3_per_mm;
}

double GCode::feature_speed(double speed, const ConfigOptionFloatsOrPercentsNullable &volumetric_flow, double mm3_per_mm) const
{
    // Orca: calibrations set linear speeds, and a path that extrudes nothing has no flow to divide by.
    if (!m_config.enable_volumetric_speeds || m_print->calib_mode() != CalibMode::Calib_None || mm3_per_mm <= 0.)
        return speed;
    const double max_volumetric_speed = FILAMENT_CONFIG(filament_max_volumetric_speed);
    return volumetric_flow.get_at(get_nozzle_config_index(m_writer.filament()->id())).get_abs_value(max_volumetric_speed) / mm3_per_mm;
}

double GCode::volumetric_speed_limit(ExtrusionRole role) const
{
    const double max_volumetric_speed          = FILAMENT_CONFIG(filament_max_volumetric_speed);
    const double max_external_volumetric_speed = FILAMENT_CONFIG(filament_max_external_volumetric_speed);
    // Orca: visible features are outer walls, what prints at the external bridge speed, and top surfaces this layer does not iron.
    const bool visible = role == erExternalPerimeter || role == erOverhangPerimeter || role == erBridgeInfill ||
                         (role == erTopSolidInfill && m_layer != nullptr &&
                          Layer::choose_ironing_extruder(m_config, m_config.spiral_mode.value, m_layer->upper_layer == nullptr) < 0);
    if (max_external_volumetric_speed <= 0. || !visible || m_print->calib_mode() != CalibMode::Calib_None)
        return max_volumetric_speed;
    return max_volumetric_speed > 0. ? std::min(max_volumetric_speed, max_external_volumetric_speed) : max_external_volumetric_speed;
}

static double xy_length(const Points3 &points)
{
    double length = 0.;
    for (size_t i = 1; i < points.size(); ++ i)
        length += unscale<double>((points[i].to_point() - points[i - 1].to_point()).cast<double>().norm());
    return length;
}

std::optional<double> GCode::distance_to_in_layer_code(const ExtrusionPath &path) const
{
    const CustomGCode::LayerPosition &position = *m_in_layer.layer_tools->in_layer_codes[m_in_layer.next].position;
    // The preview measures the length on the rounded G-code, so within this distance the point decides, and without it the length.
    const double tolerance = 0.5 + 0.001 * position.length;
    const double expected  = position.length - m_in_layer.length;
    const double at_end    = 0.01;
    // The slope of a scarf joint and the height of a contoured path depend on the whole path.
    const bool   whole     = path.z_contoured || dynamic_cast<const ExtrusionPathSloped*>(&path) != nullptr;
    const double length    = xy_length(path.polyline.points);
    const Vec2d  target    = Vec2d(position.x, position.y) + m_print->get_plate_origin().head<2>() - m_origin;

    std::optional<double> distance;
    double                start = 0.;
    for (size_t i = 1; i < path.polyline.points.size() && start < expected + tolerance; ++ i) {
        const Vec2d  a    = unscale(path.polyline.points[i - 1].to_point());
        const Vec2d  line = unscale(path.polyline.points[i].to_point()) - a;
        const double norm = line.norm();
        if (norm > 0.) {
            const double at = std::clamp((target - a).dot(line) / norm, 0., norm);
            if ((a + line * (at / norm) - target).norm() < at_end && std::abs(start + at - expected) <= tolerance &&
                (! distance || std::abs(start + at - expected) < std::abs(*distance - expected)))
                distance = start + (at < at_end ? 0. : at > norm - at_end ? norm : at);
        }
        start += norm;
    }
    if (! distance && expected + tolerance < length)
        distance = std::max(expected, 0.);
    if (! distance || *distance > length - at_end)
        return std::nullopt;
    return whole || *distance < at_end ? 0. : *distance;
}

std::string GCode::emit_in_layer_code(bool mid_path)
{
    const LayerTools        &layer_tools = *m_in_layer.layer_tools;
    const CustomGCode::Item &code        = layer_tools.in_layer_codes[m_in_layer.next ++];
    if (m_in_layer.next == layer_tools.in_layer_codes.size())
        m_in_layer.layer_tools = nullptr;

    // The path to wipe along is not the one just printed.
    if (mid_path)
        m_wipe.reset_path();
    // Skipping the object must not skip the code.
    if (! m_object_labels.second.empty() && m_writer.is_object_start_str_empty()) {
        m_writer.set_object_start_str(m_object_labels.first);
        m_writer.set_object_end_str(m_object_labels.second);
    }

    std::string gcode;
    const std::string custom_role = ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, m_writer.is_bbl_printers()) +
        ExtrusionEntity::role_to_string(erCustom) + "\n";
    if (code.type == CustomGCode::ToolChange) {
        const unsigned int extruder_id = layer_tools.extruders[++ m_in_layer.extruder];
        if (m_wipe_tower && layer_tools.has_wipe_tower) {
            const bool finish_tower_layer = m_in_layer.extruder + 1 == layer_tools.extruders.size() && layer_tools.wipe_tower_layer_ends;
            if (! m_wipe_tower->is_empty_wipe_tower_gcode(*this, extruder_id, finish_tower_layer))
                gcode += m_wipe_tower->tool_change(*this, extruder_id, finish_tower_layer);
            m_last_processor_extrusion_role = erWipeTower;
        }
        if (m_writer.need_toolchange(extruder_id)) {
            gcode += custom_role;
            gcode += this->set_extruder(extruder_id, layer_tools.print_z);
            m_last_processor_extrusion_role = erCustom;
            m_last_pos_defined              = false;
        }
        m_retract_after_last_path = false;
        return gcode;
    }

    gcode += this->retract(false, false, lift_type_in_place(ZHopType(FILAMENT_CONFIG(z_hop_types))), true);
    m_writer.add_object_end_labels(gcode);
    gcode += custom_role;
    m_last_processor_extrusion_role = erCustom;
    const std::string custom_gcode = ProcessLayer::emit_custom_gcode_per_print_z(*this, &code, m_writer.filament()->id(),
        layer_tools.extruders.front(), m_print->config());
    // The code may have moved the nozzle, so the next extrusion starts with a travel.
    m_writer.set_current_position_clear(false);
    m_last_pos_defined = false;
    if (double z = 0.; GCodeProcessor::get_last_z_from_gcode(custom_gcode, z)) {
        Vec3d position = m_writer.get_position();
        position.z()   = z;
        m_writer.set_position(position);
    }
    return gcode + custom_gcode;
}

std::string GCode::_extrude(const ExtrusionPath &path, const std::string &path_description, double speed)
{
    if (m_in_layer.layer_tools == nullptr || path.is_force_no_extrusion())
        return this->_extrude_uninterrupted(path, path_description, speed);

    std::string          gcode;
    ExtrusionPath        cut;
    const ExtrusionPath *rest = &path;
    while (m_in_layer.layer_tools != nullptr) {
        const std::optional<double> distance = this->distance_to_in_layer_code(*rest);
        if (! distance)
            break;
        if (*distance > 0.) {
            Polyline3 before, after;
            rest->polyline.split_at_length(scale_(*distance), &before, &after);
            gcode += this->_extrude_uninterrupted(ExtrusionPath(std::move(before), *rest), path_description, speed);
            m_in_layer.length += *distance;
            cut  = ExtrusionPath(std::move(after), *rest);
            rest = &cut;
        }
        gcode += this->emit_in_layer_code(rest != &path);
    }
    m_in_layer.length += xy_length(rest->polyline.points);
    return gcode + this->_extrude_uninterrupted(*rest, path_description, speed);
}

std::string GCode::_extrude_uninterrupted(const ExtrusionPath &path, const std::string &path_description, double speed)
{
    std::vector<std::vector<double>> uncut_line_lengths;
    const ExtrusionPaths pieces = this->belt_cut_at_band_edges(path, uncut_line_lengths);
    if (pieces.size() < 2)
        return this->_extrude_piece(path, path_description, speed);
    std::string gcode;
    for (size_t i = 0; i < pieces.size(); ++ i) {
        m_belt_uncut_line_lengths = &uncut_line_lengths[i];
        gcode += this->_extrude_piece(pieces[i], path_description, speed);
    }
    m_belt_uncut_line_lengths = nullptr;
    return gcode;
}

// Belt printers: whether a path is on the first layer, and its step of the slow_down_layers
// ramp, set its speed, flow and acceleration as a whole.  A wall loop runs from the belt up
// the part, so a path is cut where it crosses the edge of the first-layer band above the belt
// or of a band of the ramp, and each piece is judged on its own.  Otherwise the loop would
// take the settings of wherever its seam is all the way round.  Returns no pieces when the
// path stays in one band, and else, for each piece, the length of the uncut line each of its
// lines comes from, so that small-area flow compensation sees the line as it was.
ExtrusionPaths GCode::belt_cut_at_band_edges(const ExtrusionPath &path, std::vector<std::vector<double>> &uncut_line_lengths) const
{
    ExtrusionPaths pieces;
    // A sloped seam carries its slope along it, and a contoured path scales each line's
    // extrusion by the Z offset at the line's end, which a cut would move; both are judged
    // whole.
    if (! m_config.belt_printer.value || path.z_contoured || dynamic_cast<const ExtrusionPathSloped*>(&path) != nullptr)
        return pieces;
    // Band 0 is the first layer as on_first_layer() has it, band k > 0 the heights the ramp
    // gives step k (effective_layer_index_for_point()), the last one everything above it.
    const double first    = m_config.initial_layer_print_height.value;
    const double band     = this->first_layer_band_mm();
    const int    last     = std::max(1, m_config.slow_down_layers.value);
    auto         band_of  = [this, first, last](double h) {
        return h <= first + EPSILON ? 0 : std::clamp(this->belt_band_index(h), 1, last);
    };
    auto         band_top = [first, band](int k) { return k == 0 ? first : (k + 1) * band; };
    const Points3 &points = path.polyline.points;
    double         h_prev;
    if (points.size() < 2 || ! this->belt_path_height(path, points.front(), h_prev))
        return pieces;
    int                 band_prev = band_of(h_prev);
    Points3             current{ points.front() };
    std::vector<double> current_lengths;
    auto                extend = [&current, &current_lengths](const Point3 &p, double uncut_length) {
        if (p != current.back()) {
            current.push_back(p);
            current_lengths.push_back(uncut_length);
        }
    };
    for (size_t i = 1; i < points.size(); ++ i) {
        double h;
        this->belt_path_height(path, points[i], h);
        const int    band_i = band_of(h);
        const double length = unscale<double>((points[i] - points[i - 1]).cast<double>().norm());
        // Cut at each edge the segment crosses.  The belt is a plane, so the height is
        // linear along the segment.
        for (int k = band_prev; k != band_i; k += band_i > band_prev ? 1 : -1) {
            const double edge  = band_top(band_i > band_prev ? k : k - 1);
            const double t     = std::clamp((edge - h_prev) / (h - h_prev), 0., 1.);
            const Vec3d  cut   = points[i - 1].cast<double>() + t * (points[i] - points[i - 1]).cast<double>();
            const Point3 cut_point(cut.x(), cut.y(), cut.z());
            extend(cut_point, length);
            if (current.size() > 1) {
                pieces.emplace_back(Polyline3(current), path);
                uncut_line_lengths.emplace_back(std::move(current_lengths));
            }
            current = { cut_point };
            current_lengths.clear();
        }
        extend(points[i], length);
        h_prev    = h;
        band_prev = band_i;
    }
    if (! pieces.empty() && current.size() > 1) {
        pieces.emplace_back(Polyline3(current), path);
        uncut_line_lengths.emplace_back(std::move(current_lengths));
    }
    return pieces;
}

std::string GCode::_extrude_piece(const ExtrusionPath &path, const std::string &path_description, double speed)
{
    std::string gcode;

    const std::string  bridge_description = is_bridge(path.role()) ? path_description + " (bridge)" : std::string();
    const std::string &description        = bridge_description.empty() ? path_description : bridge_description;

    // First-layer plane evaluation: compute the path's slicing-frame point
    // once and reuse for every per-path call site below.  When the plane
    // evaluator is inactive (non-belt printers, or belt printers without
    // a Z-axis shear) `path_on_first_layer` falls back to the legacy
    // layer-id check, so behavior is bit-identical to the pre-feature path.
    const Vec3d path_point_mm = path_slicing_point(path);
    bool path_on_first_layer = this->on_first_layer(path_point_mm);
    // Multi-diameter: a merged first band is emitted above the first grid layer, but its extrusion height
    // reaches back to the bed, which makes it a first layer path.
    if (m_config.multi_nozzle_diameter_mode.value && m_layer != nullptr && !m_config.belt_printer.value)
        path_on_first_layer = m_layer->print_z - path.height <= EPSILON;
    // On a belt a path is judged by how high above the belt all of it is: it is on the first
    // layer when all of it is, and takes the slow_down_layers step of its middle.  A piece cut
    // at the edge of a band (see belt_cut_at_band_edges()) starts or ends on the edge, so
    // neither of its ends would do.
    int belt_layer = -1;
    if (m_config.belt_printer.value) {
        double lo = std::numeric_limits<double>::max(), hi = std::numeric_limits<double>::lowest(), h;
        for (const Point3 &p : path.polyline.points)
            if (this->belt_path_height(path, p, h)) {
                lo = std::min(lo, h);
                hi = std::max(hi, h);
            }
        if (lo <= hi) {
            path_on_first_layer = hi <= m_config.initial_layer_print_height.value + EPSILON;
            belt_layer = path_on_first_layer ? 0 : std::max(1, this->belt_band_index(0.5 * (lo + hi)));
        }
    }

    const ExtrusionPathSloped* sloped = dynamic_cast<const ExtrusionPathSloped*>(&path);

    const auto get_sloped_z = [&sloped, this](double z_ratio) {
        const auto height = sloped->height;
        return lerp(m_nominal_z - height, m_nominal_z, z_ratio);
    };

    bool slope_need_z_travel = false;
    if (sloped != nullptr && !sloped->is_flat()) {
        auto target_z = get_sloped_z(sloped->slope_begin.z_ratio);
        slope_need_z_travel = m_writer.will_move_z(target_z);
    }
    // Move to first point of extrusion path
    // path is 2D. But in slope lift case, lift z is done in travel_to function.
    // Add m_need_change_layer_lift_z when change_layer in case of no lift if m_last_pos is equal to path.first_point() by chance
    Point first_point = path.first_point();
    if (!m_last_pos_defined || m_last_pos.to_point() != first_point || m_need_change_layer_lift_z ||
        slope_need_z_travel) {
        const bool _last_pos_undefined = !m_last_pos_defined;

        double z = DBL_MAX;
        if (sloped != nullptr) {
            z =  get_sloped_z(sloped->slope_begin.z_ratio);
        } else if (path.z_contoured && !path.polyline.lines().empty()) {
            z = unscale_(path.polyline.lines().begin()->a.z()) + m_nominal_z;
        }

        // The writer's first-layer test judges the travel like the path it leads to.
        m_belt_travel_target = &path;
        gcode += this->travel_to(first_point, path.role(), "move to first " + description + " point", z);
        m_belt_travel_target = nullptr;

        // Orca: ensure Z matches planned layer height
        if (!slope_need_z_travel && (_last_pos_undefined || m_need_change_layer_lift_z)) {
            const std::string z_sync_comment = _last_pos_undefined ?
                "ensure Z matches planned layer height" : ""; // no comment for normal layer-Z lift
            gcode += this->writer().travel_to_z(m_nominal_z, z_sync_comment, true);
        }
        m_need_change_layer_lift_z = false;
    }
    // Orca: the travel off the last wall is done; extrude_perimeters() sets this again after an outer wall.
    m_retract_after_last_path = false;

    if (path.z_contoured && !path.polyline.lines().empty()) {
        double current_z = m_writer.get_position().z();
        double first_z = unscale_(path.polyline.lines().begin()->a.z()) + m_nominal_z;
        if (GCodeFormatter::quantize_xyz(first_z, m_config.high_precision_gcode.value) !=
            GCodeFormatter::quantize_xyz(current_z, m_config.high_precision_gcode.value)) {
            gcode += m_writer.travel_to_z(first_z, "set Z for contouring", true);
        }
    }
    if (!path.z_contoured && sloped == nullptr) {
        double current_z = m_writer.get_position().z();
        if (GCodeFormatter::quantize_xyz(current_z, m_config.high_precision_gcode.value) !=
            GCodeFormatter::quantize_xyz(m_nominal_z, m_config.high_precision_gcode.value)) {
            gcode += this->writer().travel_to_z(m_nominal_z, "reset Z after contouring", true);
        }
    }

    // if needed, write the gcode_label_objects_end then gcode_label_objects_start
    // should be already done by travel_to, but just in case
    m_writer.add_object_change_labels(gcode);

    // compensate retraction
    gcode += this->unretract();
    m_config.apply(m_calib_config);

    // Orca: optimize for Klipper, set acceleration and jerk in one command
    unsigned int acceleration_i = 0;
    double jerk = 0;
    // adjust acceleration
    const size_t nozzle = get_nozzle_config_index(m_writer.filament()->id());
    if (m_config.default_acceleration.get_at(nozzle) > 0) {
        const ExtrusionRole role = path.role();
        // Rack printers follow Bambu Studio 2.9.2, which has no bridge acceleration: bridges take the default
        // acceleration and overhang walls the outer wall acceleration.
        const bool   rack_printer        = m_config.handle_hotend_as_extruder.value;
        const double bridge_acceleration = is_bridge(role) && !rack_printer ?
            m_config.bridge_acceleration.get_at(nozzle).get_abs_value(m_config.outer_wall_acceleration.get_at(nozzle)) : 0.;
        const double sparse_infill_acceleration = role == erInternalInfill ?
            m_config.sparse_infill_acceleration.get_at(nozzle).get_abs_value(m_config.default_acceleration.get_at(nozzle)) : 0.;
        const double internal_solid_infill_acceleration = role == erSolidInfill ?
            m_config.internal_solid_infill_acceleration.get_at(nozzle).get_abs_value(m_config.default_acceleration.get_at(nozzle)) : 0.;
        double acceleration;
        if (path_on_first_layer && m_config.initial_layer_acceleration.get_at(nozzle) > 0) {
            acceleration = m_config.initial_layer_acceleration.get_at(nozzle);
#if 0
        } else if (this->object_layer_over_raft() && m_config.first_layer_acceleration_over_raft.value > 0) {
            acceleration = m_config.first_layer_acceleration_over_raft.value;
#endif
        } else if (bridge_acceleration > 0) {
            acceleration = bridge_acceleration;
        } else if (sparse_infill_acceleration > 0) {
            acceleration = sparse_infill_acceleration;
        } else if (internal_solid_infill_acceleration > 0) {
            acceleration = internal_solid_infill_acceleration;
        } else if (m_config.outer_wall_acceleration.get_at(nozzle) > 0 &&
                   (is_external_perimeter(role) || (rack_printer && role == erOverhangPerimeter))) {
            acceleration = m_config.outer_wall_acceleration.get_at(nozzle);
        } else if (m_config.inner_wall_acceleration.get_at(nozzle) > 0 && is_internal_perimeter(role)) {
            acceleration = m_config.inner_wall_acceleration.get_at(nozzle);
        } else if (m_config.top_surface_acceleration.get_at(nozzle) > 0 && is_top_surface(role)) {
            acceleration = m_config.top_surface_acceleration.get_at(nozzle);
        } else {
            acceleration = m_config.default_acceleration.get_at(nozzle);
        }
        acceleration_i = (unsigned int)floor(acceleration + 0.5);
    }

    // adjust X Y jerk
    if (NOZZLE_CONFIG(default_jerk) > 0) {
        if (path_on_first_layer && NOZZLE_CONFIG(initial_layer_jerk) > 0) {
            jerk = NOZZLE_CONFIG(initial_layer_jerk);
        } else if (NOZZLE_CONFIG(outer_wall_jerk) > 0 && is_external_perimeter(path.role())) {
             jerk = NOZZLE_CONFIG(outer_wall_jerk);
        } else if (NOZZLE_CONFIG(inner_wall_jerk) > 0 && is_internal_perimeter(path.role())) {
            jerk = NOZZLE_CONFIG(inner_wall_jerk);
        } else if (NOZZLE_CONFIG(top_surface_jerk) > 0 && is_top_surface(path.role())) {
            jerk = NOZZLE_CONFIG(top_surface_jerk);
        } else if (NOZZLE_CONFIG(infill_jerk) > 0 && is_infill(path.role())) {
            jerk = NOZZLE_CONFIG(infill_jerk);
        }
        else {
            jerk = NOZZLE_CONFIG(default_jerk);
        }
    }

    if (m_writer.get_gcode_flavor() == gcfKlipper) {
        gcode += m_writer.set_accel_and_jerk(acceleration_i, jerk);

    } else {
        gcode += m_writer.set_print_acceleration(acceleration_i);
        gcode += m_writer.set_jerk_xy(jerk);
    }

    // calculate effective extrusion length per distance unit (e_per_mm)
    const double _mm3_per_mm = extrusion_mm3_per_mm(path, path_on_first_layer);
    // Rack printers, as Bambu Studio: the volumetric speed limit is applied to the geometric volume of the path.
    // Flow ratios scale the extruded amount but not the speed the limit allows.
    const double _cap_mm3_per_mm = m_config.handle_hotend_as_extruder.value ? path.mm3_per_mm : _mm3_per_mm;

    // Rack printers: a path of the first object layer over a raft with a gap. Bambu Studio 2.9.2 keeps the walls
    // of that layer at their own speed and lays its bottom surface at the bridge speed.
    const bool object_bottom_over_raft_gap = m_config.handle_hotend_as_extruder.value && ! path_on_first_layer &&
        m_layer != nullptr && m_layer->object()->slicing_parameters().has_raft() &&
        m_layer->object()->slicing_parameters().gap_raft_object > 0 &&
        m_layer->print_z - path.height <= m_layer->object()->slicing_parameters().object_print_z_min + EPSILON;

    // Mixed-color sublayer: report the sub-layer height as the effective extrusion height.
    const float effective_height = m_sub_layer_flow_ratio > 0.0 ? static_cast<float>(m_sub_layer_height) : path.height;

    // _mm3_per_mm already includes the filament flow ratio, so convert it with the bare cross-section
    // rather than e_per_mm3(), which would apply the ratio a second time.
    double e_per_mm = _mm3_per_mm / m_writer.filament()->filament_crossection();

    // The speed that the overhang speeds in % refer to: the wall speed, limited by the volumetric speed and the scarf seam.
    const auto overhang_ref_speed = [this, &path, _mm3_per_mm, _cap_mm3_per_mm, sloped]() {
        const double max_volumetric_speed = volumetric_speed_limit(path.role());
        double ref_speed = is_external_perimeter(path.role()) ? FEATURE_SPEED(outer_wall, _mm3_per_mm) : FEATURE_SPEED(inner_wall, _mm3_per_mm);
        if (ref_speed == 0)
            ref_speed = max_volumetric_speed / _cap_mm3_per_mm;
        if (max_volumetric_speed > 0)
            ref_speed = std::min(ref_speed, max_volumetric_speed / _cap_mm3_per_mm);
        if (sloped)
            ref_speed = std::min(ref_speed, m_config.scarf_joint_speed.get_abs_value(ref_speed));
        return ref_speed;
    };

    // overhang_totally_speed: a fully overhanging wall that is not a straight line prints at this speed instead of the
    // bridge speed, because nothing holds it up and it curls at bridge speed (#16577). A straight one is the edge of a
    // bridge and keeps the bridge speed. 0 leaves both at the speed they get without this setting. Like the other
    // overhang speeds, it is at most their reference wall speed, and with Slow down for curled perimeters at most the
    // 75-87% overhang speed, so these walls don't print faster than the overhang before them.
    bool use_overhang_totally_speed = false;
    if (speed == -1 && path.role() == erOverhangPerimeter && path.overhang_degree == FULLY_OVERHANGING_CURVE &&
        NOZZLE_CONFIG(enable_overhang_speed)) {
        const double ref_speed     = overhang_ref_speed();
        const double totally_speed = fully_overhanging_wall_speed(ref_speed);
        if (totally_speed > 0.) {
            speed = totally_speed;
            use_overhang_totally_speed = true;
        }
    }
    // set speed
    if (speed == -1) {
        if (path.role() == erPerimeter) {
            speed = FEATURE_SPEED(inner_wall, _mm3_per_mm);
            if (sloped) {
                speed = std::min(speed, m_config.scarf_joint_speed.get_abs_value(speed));
            }
        } else if (path.role() == erExternalPerimeter) {
            speed = FEATURE_SPEED(outer_wall, _mm3_per_mm);
            if (sloped) {
                speed = std::min(speed, m_config.scarf_joint_speed.get_abs_value(speed));
            }
        } else if(path.role() == erInternalBridgeInfill) {
            speed = feature_speed(m_config.internal_bridge_speed.get_at(nozzle).get_abs_value(m_config.bridge_speed.get_at(nozzle)),
                                  m_config.internal_bridge_volumetric_flow, _mm3_per_mm);
        } else if (path.role() == erOverhangPerimeter || path.role() == erSupportTransition || path.role() == erBridgeInfill) {
            speed = FEATURE_SPEED(bridge, _mm3_per_mm);
        } else if (path.role() == erInternalInfill) {
            speed = FEATURE_SPEED(sparse_infill, _mm3_per_mm);
        } else if (path.role() == erSolidInfill) {
            speed = FEATURE_SPEED(internal_solid_infill, _mm3_per_mm);
        } else if (path.role() == erTopSolidInfill) {
            speed = FEATURE_SPEED(top_surface, _mm3_per_mm);
        } else if (path.role() == erIroning) {
            const size_t filament_idx = get_filament_config_index(m_writer.filament()->id());
            speed = m_config.filament_ironing_speed.is_nil(filament_idx)
                ? m_config.ironing_speed.value
                : m_config.filament_ironing_speed.get_at(filament_idx);
        } else if (path.role() == erBottomSurface) {
            speed = FEATURE_SPEED(initial_layer_infill, _mm3_per_mm);
            // Rack printers, as Bambu Studio 2.9.2: the first object layer over a raft bridges the gap above
            // the raft interface, its bottom surface is laid at the bridge speed.
            if (object_bottom_over_raft_gap)
                speed = FEATURE_SPEED(bridge, _mm3_per_mm);
        } else if (path.role() == erGapFill) {
            speed = FEATURE_SPEED(gap_infill, _mm3_per_mm);
        } else if (path.role() == erSupportMaterial || path.role() == erSkirt || path.role() == erBrim) {
            //FIXME skirt and brim use the support speed of the 1st object printed.
            speed = FEATURE_SPEED(support, _mm3_per_mm);
        } else if (path.role() == erSupportMaterialInterface) {
            speed = FEATURE_SPEED(support_interface, _mm3_per_mm);
        } else {
            throw Slic3r::InvalidArgument("Invalid speed");
        }
    }
    //BBS: if not set the speed, then use the filament_max_volumetric_speed directly
    double filament_max_volumetric_speed = FILAMENT_CONFIG(filament_max_volumetric_speed);
    if (FILAMENT_CONFIG(filament_adaptive_volumetric_speed)){
        double fitted_value = calc_max_volumetric_speed(path.height, path.width, FILAMENT_CONFIG(volumetric_speed_coefficients));
        filament_max_volumetric_speed = std::min(filament_max_volumetric_speed, fitted_value);
    }

    if (speed == 0)
        speed = filament_max_volumetric_speed / _cap_mm3_per_mm;
    // Use the belt-aware effective layer index when on a belt printer so
    // the speed fade tracks perpendicular distance from the plane on
    // belt printers; otherwise this falls back to the slicing layer id.
    const int _layer = belt_layer >= 0 ? belt_layer : this->effective_layer_index_for_point(path_point_mm);
    // Belt printers: a tilted layer runs from the belt to the top of the part, so the
    // "first layers" the fan stays off for are a band along the belt. Mark where the
    // extrusion enters and leaves it, per segment, for the cooling buffer.
    const bool belt_band_tags   = m_enable_cooling_markers && m_config.belt_printer.value;
    const int  belt_band_layers = belt_band_tags ? m_config.close_fan_the_first_x_layers.get_at(m_writer.filament()->id()) : 0;
    auto tag_belt_band = [this, &gcode, &path, &path_point_mm, belt_band_tags, belt_band_layers](const Point3 &p) {
        if (! belt_band_tags)
            return;
        double     h;
        const int  layer   = this->belt_path_height(path, p, h) ? this->belt_band_index(h) : this->effective_layer_index_for_point(path_point_mm);
        const bool in_band = layer < belt_band_layers;
        if (in_band != m_belt_in_band) {
            gcode += in_band ? ";_BELT_BAND_START\n" : ";_BELT_BAND_END\n";
            m_belt_in_band = in_band;
        }
    };
    if (path_on_first_layer || (object_layer_over_raft() && ! m_config.handle_hotend_as_extruder.value)) {
        //BBS: for solid infill of first layer, speed can be higher as long as
        //wall lines have be attached
        if (path.role() != erBottomSurface) {
            // Rack printers follow Bambu Studio 2.9.2: everything laid on the bed but the bottom surface prints at
            // the first layer speed, also the supports, the skirt and a sparse infill without a bottom shell.
            const bool use_first_layer_speed = is_perimeter(path.role()) || path.role() == erBrim ||
                                               (path_on_first_layer && m_config.handle_hotend_as_extruder.value);
            speed = use_first_layer_speed ? FEATURE_SPEED(initial_layer, _mm3_per_mm) :
                                            FEATURE_SPEED(initial_layer_infill, _mm3_per_mm);
        }
    } else if (m_config.slow_down_layers > 1 && m_config.raft_layers == 0) {
        if (_layer > 0 && _layer < m_config.slow_down_layers) {
            const auto first_layer_speed =
                is_perimeter(path.role())
                    ? FEATURE_SPEED(initial_layer, _mm3_per_mm)
                    : FEATURE_SPEED(initial_layer_infill, _mm3_per_mm);
            if (first_layer_speed < speed) {
                speed = std::min(
                    speed,
                    Slic3r::lerp(first_layer_speed, speed,
                                (double) (_layer) / m_config.slow_down_layers));
            }
        }
    } else if (m_config.slow_down_layers > 1 && m_config.raft_layers > 0 ) {
        
        if (_layer > m_config.raft_layers && (_layer - m_config.raft_layers) < m_config.slow_down_layers) {
            const auto first_layer_speed 
                = is_perimeter(path.role()) ? FEATURE_SPEED(initial_layer, _mm3_per_mm) :
                                                                       FEATURE_SPEED(initial_layer_infill, _mm3_per_mm);
            if (first_layer_speed < speed) {
                speed = std::min(speed, Slic3r::lerp(first_layer_speed, speed,
                                                     (double) (_layer - m_config.raft_layers) / m_config.slow_down_layers));
            }
        }
    }
    // Override skirt speed if set
    if (path.role() == erSkirt) {
        const double skirt_speed = m_config.skirt_speed.value;
        if (skirt_speed > 0.0)
        speed = skirt_speed;
    }
    //BBS: remove this config
    //else if (this->object_layer_over_raft())
    //    speed = m_config.get_abs_value("first_layer_speed_over_raft", speed);
    //if (m_config.max_volumetric_speed.value > 0) {
    //    // cap speed with max_volumetric_speed anyway (even if user is not using autospeed)
    //    speed = std::min(
    //        speed,
    //        m_config.max_volumetric_speed.value / _mm3_per_mm
    //    );
    //}
    const double max_volumetric_speed = volumetric_speed_limit(path.role());
    if (max_volumetric_speed > 0) {
        // cap speed with max_volumetric_speed anyway (even if user is not using autospeed)
        speed = std::min(speed, max_volumetric_speed / _cap_mm3_per_mm);
    }
    // ORCA: resonance‑avoidance on short external perimeters
{
    double ref_speed = speed;  // stash the pre‑cap speed
    if (path.role() == erExternalPerimeter
        && m_config.resonance_avoidance.value) {

        // if our original speed was above “max”, disable RA for this loop
        if (ref_speed > m_config.max_resonance_avoidance_speed.value) {
            m_resonance_avoidance = false;
        }

        // re‑apply volumetric cap
        if (max_volumetric_speed > 0) {
            speed = std::min(
                speed,
                max_volumetric_speed / _cap_mm3_per_mm
            );
        }

            // if still in avoidance mode and under "max", adjust speed:
            // - speeds in lower half of range: clamp down to "min"
            // - speeds in upper half of range: boost up to "max"
        if (m_resonance_avoidance && speed < m_config.max_resonance_avoidance_speed.value) {
            // ORCA: a wall the volumetric limit keeps below "max" cannot be boosted, so it clamps down to "min".
            const bool can_boost = max_volumetric_speed <= 0 ||
                                   m_config.max_resonance_avoidance_speed.value <= max_volumetric_speed / _cap_mm3_per_mm;
            if (!can_boost || speed < m_config.min_resonance_avoidance_speed.value +
                            ((m_config.max_resonance_avoidance_speed.value - m_config.min_resonance_avoidance_speed.value) / 2)) {
                speed = std::min(speed, m_config.min_resonance_avoidance_speed.value);
            } else {
                speed = m_config.max_resonance_avoidance_speed.value;
            }
        }

        // reset flag for next segment
        m_resonance_avoidance = true;
    }
}
    
    bool requires_segmented_extrusion = false;
    // A uniform fan state can be represented by the normal path-wide marker. Only a
    // transition within the path requires point-by-point emission.
    bool path_overhang_fan_active = false;
    std::vector<ProcessedPoint> new_points {};
    // Orca: Keep overhang metadata opt-in because every emitted value increases the final G-code size.
    // Supports and the other unmeasured roles get none: the preview shows them as N/A.
    const bool emit_overhangs = m_config.gcode_overhangs && GCodeProcessor::measures_overhang(path.role());

    const bool need_overhang_detection = NOZZLE_CONFIG(enable_overhang_speed) ||
        (FILAMENT_CONFIG(enable_overhang_bridge_fan) && m_enable_cooling_markers);

    // ORCA: Only walls are overhangs. Bridge infill spans a gap between its anchors at the bridge speed, so its lines are
    // not measured against the layer below, which would split them and slow them down wherever they pass near its edge.
    if (need_overhang_detection && !path_on_first_layer && !object_layer_over_raft() && is_perimeter(path.role())) {
            const double ref_speed = overhang_ref_speed();
            
            // Keep the legacy curve intact when mild-overhang slowdown is disabled.
            const auto overhang_speed = [ref_speed](const FloatOrPercent &setting) {
                const double value = setting.get_abs_value(ref_speed);
                return FloatOrPercent{value < 0.5 ? ref_speed : value, false};
            };
            ConfigOptionPercents overhang_overlap_levels({90, 75, 50, 25, 13, 0});
            ConfigOptionFloatsOrPercents dynamic_overhang_speeds(
                {FloatOrPercent{ref_speed, false},
                 overhang_speed(NOZZLE_CONFIG(overhang_1_4_speed)),
                 overhang_speed(NOZZLE_CONFIG(overhang_2_4_speed)),
                 overhang_speed(NOZZLE_CONFIG(overhang_3_4_speed)),
                 overhang_speed(NOZZLE_CONFIG(overhang_4_4_speed)),
                 FloatOrPercent{FEATURE_SPEED(bridge, _mm3_per_mm), false}});
            const bool slow_curled_perimeters = NOZZLE_CONFIG(slowdown_for_curled_perimeters);
            if (slow_curled_perimeters)
                dynamic_overhang_speeds.values.back() = dynamic_overhang_speeds.values[4];

            const double mild_overhang_speed = NOZZLE_CONFIG(overhang_0_4_speed).get_abs_value(ref_speed);
            if (NOZZLE_CONFIG(enable_overhang_speed) && mild_overhang_speed >= 0.5) {
                // Anchor 0% to the actual path speed (including resonance avoidance and small
                // perimeter limits), while percentage settings still resolve against ref_speed.
                dynamic_overhang_speeds.values.front() = FloatOrPercent{mild_overhang_speed, false};
                dynamic_overhang_speeds.values.insert(dynamic_overhang_speeds.values.begin(), FloatOrPercent{speed, false});
                overhang_overlap_levels.values.insert(overhang_overlap_levels.values.begin(), 100);
            }

            // ORCA: Lets the path be split where the overhang fan switches, not only where the speed changes.
            // Overhang perimeters are cooled regardless of overlap.
            float fan_overlap_threshold = -1.f;
            if (FILAMENT_CONFIG(enable_overhang_bridge_fan) && m_enable_cooling_markers && path.role() != erOverhangPerimeter)
                fan_overlap_threshold = overhang_fan_overlap_threshold(FILAMENT_CONFIG(overhang_fan_threshold));

            // ORCA: Overhang speeds above the wall speed only speed up when the user allows it, so profiles and projects
            // that set them keep printing at the wall speed. Only paths printed at the wall speed itself are sped up:
            // scarf seams, and walls whose speed small perimeters, slow-down layers or resonance avoidance changed, keep
            // the speed those settings chose. The estimator leaves overhang walls at their own speed.
            const bool allow_speedup = NOZZLE_CONFIG(enable_overhang_speed) && NOZZLE_CONFIG(allow_overhang_speedup) &&
                sloped == nullptr && std::abs(speed - ref_speed) <= EPSILON;
            const double volumetric_speed = max_volumetric_speed > 0 ? max_volumetric_speed / _mm3_per_mm :
                                                                        std::numeric_limits<double>::infinity();
            // ORCA: A wall and the contours of the layer below it are simplified separately: the wall by the
            // resolution, or by Arachne within the maximum wall deviation if that is larger, and the contours when
            // slicing by 0.0025mm (see params_base.resolution in PrintObjectSlice.cpp). Slicing skips that at the
            // finest resolutions, where the 0.0025mm still counts as a small margin, as the tooltip says.
            double wall_error = m_config.resolution.value;
            if (m_config.wall_generator.value == PerimeterGeneratorType::Arachne)
                wall_error = std::max(wall_error, m_config.wall_maximum_deviation.value);
            const double contour_error = wall_error + 0.0025;

            new_points = m_extrusion_quality_estimator.estimate_extrusion_quality(
                path, overhang_overlap_levels, dynamic_overhang_speeds, ref_speed, speed, slow_curled_perimeters, fan_overlap_threshold,
                allow_speedup ? static_cast<float>(volumetric_speed) : 0.f, static_cast<float>(contour_error));
            // A rack bridge keeps its bridge speed across the entire span, including the wall edges.
            const bool rack_bridge_speed = m_config.handle_hotend_as_extruder.value && path.role() == erBridgeInfill;
            // A fully overhanging wall at overhang_totally_speed keeps it along its whole length.
            if (!NOZZLE_CONFIG(enable_overhang_speed) || use_overhang_totally_speed || rack_bridge_speed)
                for (ProcessedPoint &point : new_points)
                    point.speed = speed;
            requires_segmented_extrusion = std::any_of(new_points.begin(), new_points.end(),
                [speed](const ProcessedPoint &point) { return fabs(double(point.speed) - speed) > 1; }); // Ignore small speed variations (under 1mm/sec)
            if (FILAMENT_CONFIG(enable_overhang_bridge_fan) && m_enable_cooling_markers && fan_overlap_threshold >= 0.f &&
                !new_points.empty()) {
                path_overhang_fan_active = new_points.front().overlap <= fan_overlap_threshold;
                // An overhang-fan state change needs separate extrusion moves so the cooling buffer can insert
                // the corresponding fan command between them. No move starts at the last point, so its state does not
                // count.
                const auto last_point = std::prev(new_points.end());
                requires_segmented_extrusion = requires_segmented_extrusion ||
                    std::adjacent_find(new_points.begin(), last_point, [fan_overlap_threshold](
                                       const ProcessedPoint &previous, const ProcessedPoint &current) {
                        return (previous.overlap <= fan_overlap_threshold) != (current.overlap <= fan_overlap_threshold);
                    }) != last_point;
            }
    }

    // Orca: Keep visualization independent of the speed/fan options: every emitted move is sampled
    // without changing the toolpath geometry. The first layer and layers over a raft have no
    // meaningful model-layer support reference.
    // Use the configured transition between the wall and its overhang.
    if ((m_rack_smooth_prev_speed > 0. || m_rack_smooth_next_speed > 0.) && sloped == nullptr && ! path_on_first_layer &&
        ! path.z_contoured && path.polyline.size() >= 2) {
        std::vector<ProcessedPoint> smooth_points = new_points;
        if (smooth_points.empty())
            for (const auto &point : path.polyline.points)
                smooth_points.push_back({point, float(speed), 1.f});
        if (rack_smooth_speed_transition(smooth_points, m_rack_smooth_prev_speed, m_rack_smooth_next_speed, 4.)) {
            new_points                   = std::move(smooth_points);
            requires_segmented_extrusion = true;
        }
    }

    const bool use_footprint = overhang_uses_printed_footprint(path.role());
    const Layer *overhang_support_layer = m_layer != nullptr ? m_layer->lower_layer : nullptr;
    // Later mixed passes rest on the preceding fill pass. Walls still follow the model contours.
    const bool repeated_fill = use_footprint && m_repeated_sub_layer;
    const bool can_estimate_metadata = !repeated_fill && !path_on_first_layer && !object_layer_over_raft() &&
        (is_perimeter(path.role()) || (use_footprint && overhang_support_layer != nullptr));
    ExtrusionQualityEstimator &metadata_estimator = use_footprint ? m_infill_overhang_estimator : m_wall_overhang_estimator;
    if (emit_overhangs && can_estimate_metadata && use_footprint)
        m_infill_overhang_estimator.select_infill_support(overhang_support_layer, !should_disable_arc_fitting());

    double F = speed * 60;  // convert mm/sec to mm/min
    
    // Orca: Dynamic PA
    // If adaptive PA is enabled, by default evaluate PA on all extrusion moves
    // The PA settings and the PA_CHANGE tags use the filament config index of the filament's extruder variant
    const unsigned int pa_config_index = (unsigned int) get_filament_config_index(m_writer.filament()->id());
    const bool adaptive_pa = m_config.adaptive_pressure_advance.get_at(pa_config_index) && m_config.enable_pressure_advance.get_at(pa_config_index);
    const bool adaptive_pa_overhangs = adaptive_pa && m_config.adaptive_pressure_advance_overhangs.get_at(pa_config_index);
    bool is_pa_calib = m_curr_print->calib_mode() == CalibMode::Calib_PA_Line ||
                       m_curr_print->calib_mode() == CalibMode::Calib_PA_Pattern ||
                       m_curr_print->calib_mode() == CalibMode::Calib_PA_Tower;
    bool evaluate_adaptive_pa = false;
    bool role_change = (m_last_extrusion_role != path.role());
    if (!is_pa_calib && adaptive_pa) {
        evaluate_adaptive_pa = true;
        // If we have already emmited a PA change because the m_multi_flow_segment_path_pa_set is set
        // skip re-issuing the PA change tag.
        if (m_multi_flow_segment_path_pa_set && evaluate_adaptive_pa)
            evaluate_adaptive_pa = false;
        // TODO: Explore forcing evaluation of PA if a role change is happening mid extrusion.
        // TODO: This would enable adapting PA for overhang perimeters as they are part of the current loop
        // TODO: The issue with simply enabling PA evaluation on a role change is that the speed change
        // TODO: is issued before the overhang perimeter role change is triggered
        // TODO: because for some reason (maybe path segmentation upstream?) there is a short path extruded
        // TODO: with the overhang speed and flow before the role change is flagged in the path.role() function.
        if(role_change)
            evaluate_adaptive_pa = true;
    }
    // Orca: End of dynamic PA trigger flag segment
    
    //Orca: process custom gcode for extrusion role change
    if (path.role() != m_last_extrusion_role) {
        const auto current_filament_id = m_writer.filament()->id();
        const std::string& machine_role_change_gcode  = m_config.change_extrusion_role_gcode.value;
        const std::string& filament_role_change_gcode = m_config.filament_change_extrusion_role_gcode.get_at(current_filament_id);
        const std::string& process_role_change_gcode  = m_config.process_change_extrusion_role_gcode.value;

        if (!machine_role_change_gcode.empty() || !filament_role_change_gcode.empty() || !process_role_change_gcode.empty()) {
            DynamicConfig config;
            config.set_key_value("extrusion_role", new ConfigOptionString(extrusion_role_to_string_for_parser(path.role())));
            config.set_key_value("last_extrusion_role", new ConfigOptionString(extrusion_role_to_string_for_parser(m_last_extrusion_role)));
            config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index + 1));
            config.set_key_value("layer_z", new ConfigOptionFloat(m_layer == nullptr ? m_last_height : m_layer->print_z));

            const auto append_role_gcode = [this, current_filament_id, &config, &gcode](const std::string& key, const std::string& templ) {
                if (templ.empty())
                    return;
                gcode += this->placeholder_parser_process(key, templ, current_filament_id, &config) + "\n";
            };

            append_role_gcode("change_extrusion_role_gcode", machine_role_change_gcode);
            append_role_gcode("filament_change_extrusion_role_gcode", filament_role_change_gcode);
            append_role_gcode("process_change_extrusion_role_gcode", process_role_change_gcode);
        }
    }

    // extrude arc or line
    if (m_enable_extrusion_role_markers) {
        if (path.role() != m_last_extrusion_role) {
            char buf[32];
            sprintf(buf, ";_EXTRUSION_ROLE:%d\n", int(path.role()));
            gcode += buf;
      }
    }

    m_last_extrusion_role = path.role();

    // adds processor tags and updates processor tracking data
    // PrusaMultiMaterial::Writer may generate GCodeProcessor::Height_Tag lines without updating m_last_height
    // so, if the last role was erWipeTower we force export of GCodeProcessor::Height_Tag lines
    bool last_was_wipe_tower = (m_last_processor_extrusion_role == erWipeTower);
    char buf[64];
    assert(is_decimal_separator_point());

    if (path.role() != m_last_processor_extrusion_role) {
        m_last_processor_extrusion_role = path.role();
        // Orca: The processor may have reset the value while handling an intervening non-model section
        // (for example a wipe tower), so always emit the first value of a newly entered role.
        if (emit_overhangs)
            m_last_overhang_percentage = -1.0f;
        sprintf(buf, ";%s%s\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, m_writer.is_bbl_printers()).c_str(), ExtrusionEntity::role_to_string(m_last_processor_extrusion_role).c_str());
        gcode += buf;
    }

    // Orca: must stay before the PA_CHANGE tag: Adaptive PA reads the line right after that tag.
    if (m_outer_overhang_tag_pending) {
        m_outer_overhang_tag_pending = false;
        gcode += ";" + GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Outer_Overhang_Wall, m_writer.is_bbl_printers()) + "\n";
    }

    if (last_was_wipe_tower || m_last_width != path.width) {
        m_last_width = path.width;
        sprintf(buf, ";%s%g\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Width, m_writer.is_bbl_printers()).c_str(), m_last_width);
        gcode += buf;
    }

    if (last_was_wipe_tower || std::abs(m_last_height - effective_height) > EPSILON) {
        m_last_height = effective_height;
        sprintf(buf, ";%s%g\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Height, m_writer.is_bbl_printers()).c_str(), m_last_height);
        gcode += buf;
    }

    // Orca: The contour offset is measured between slice planes, not extrusion tops. Export their actual
    // spacing per object so adaptive layers, differing object profiles and shifted slicing planes retain
    // the correct angular denominator. Zero marks a missing reference and enables the legacy fallback.
    if (emit_overhangs) {
        const float z_distance = !repeated_fill && m_layer != nullptr && overhang_support_layer != nullptr ?
            static_cast<float>(std::max(0.0, m_layer->slice_z - overhang_support_layer->slice_z)) : 0.0f;
        if (std::abs(z_distance - m_last_overhang_z_distance) > EPSILON) {
            sprintf(buf, ";%s%g\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Overhang_Z_Distance, m_writer.is_bbl_printers()).c_str(), z_distance);
            gcode += buf;
            m_last_overhang_z_distance = z_distance;
        }
    }

    // Orca: A move that extrudes nothing has no bead to measure. Adaptive PA also takes a G1 with an E anywhere in it
    // for an extrusion, and the marker of a profile has one.
    const bool emit_move_overhangs = emit_overhangs && !path.is_force_no_extrusion();
    // Orca: Round percentages to one decimal and emit only changes to limit metadata growth.
    const auto round_overhang = [](float percentage) {
        return std::round(10.0f * std::clamp(percentage, 0.0f, GCodeProcessor::MAX_OVERHANG_PERCENTAGE)) * 0.1f;
    };
    auto append_overhang_percentage = [this, &gcode, emit_move_overhangs, &round_overhang](float percentage) {
        if (!emit_move_overhangs)
            return;
        percentage = round_overhang(percentage);
        if (std::abs(percentage - m_last_overhang_percentage) <= 0.01f)
            return;
        char overhang_buf[64];
        sprintf(overhang_buf, ";%s%g\n", GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Overhang, m_writer.is_bbl_printers()).c_str(), percentage);
        gcode += overhang_buf;
        m_last_overhang_percentage = percentage;
    };
    // Profiles supplement the scalar maximum for readers that support local colors. Arc values are
    // point samples; line values cover equal-length cells. Uniform data needs only the scalar tag.
    // A run of equal cells is written once as value*count, with offsets counting cells, and each chunk
    // stays a short comment line.
    auto append_overhang_profile = [&](std::vector<float> &profile, GCodeProcessor::ETags tag) {
        for (float &percentage : profile)
            percentage = round_overhang(percentage);
        append_overhang_percentage(profile.empty() ? 0.0f : *std::max_element(profile.begin(), profile.end()));
        if (profile.empty() || std::all_of(profile.begin(), profile.end(), [&](float p) { return p == profile.front(); }))
            return false;
        constexpr size_t chunk_length = 96;
        for (size_t offset = 0; offset < profile.size();) {
            gcode += ";" + GCodeProcessor::reserved_tag(tag, m_writer.is_bbl_printers()) + std::to_string(profile.size()) + "," + std::to_string(offset);
            for (size_t length = 0; length < chunk_length && offset < profile.size();) {
                const size_t run_end = size_t(std::find_if(profile.begin() + offset, profile.end(),
                    [&](float p) { return p != profile[offset]; }) - profile.begin());
                const int written = run_end - offset > 1 ? sprintf(buf, ",%.1f*%zu", profile[offset], run_end - offset) :
                                                           sprintf(buf, ",%.1f", profile[offset]);
                gcode += buf;
                length += size_t(written);
                offset = run_end;
            }
            gcode += '\n';
        }
        return true;
    };
    const bool perimeter = is_perimeter(path.role());
    const double cell_length = metadata_estimator.overhang_sample_spacing(path.width, perimeter);
    const double outer_wall_tolerance = is_external_perimeter(path.role()) ? m_config.resolution.value + 0.0025 : 0.;
    auto append_line_overhang = [&](const Vec3d &start, const Vec3d &end) {
        if (!emit_move_overhangs)
            return false;
        if (!can_estimate_metadata) {
            append_overhang_percentage(0.0f);
            return false;
        }
        const size_t intervals = size_t(std::clamp(std::ceil((end - start).head<2>().norm() / cell_length), 1.0,
            double(GCodeProcessor::MAX_OVERHANG_PROFILE_SAMPLES)));
        auto profile = metadata_estimator.estimate_overhang_line_percentages(start, end, path.width, intervals,
            perimeter, outer_wall_tolerance);
        return append_overhang_profile(profile, GCodeProcessor::ETags::Overhang_Line);
    };
    // The space before the marker ends the last parameter for tools that rewrite one, such as the spiral vase.
    auto bind_overhang_profile = [&](bool has_profile, GCodeProcessor::ETags marker) {
        if (has_profile) {
            assert(!gcode.empty() && gcode.back() == '\n');
            gcode.insert(gcode.size() - 1, " ;" + GCodeProcessor::reserved_tag(marker, m_writer.is_bbl_printers()));
        }
    };
    
    // Orca: Dynamic PA
    // Post processor flag generation code segment when option to emit only at role changes is enabled
    // Variables published to the post processor:
    // 1) Tag to trigger a PA evaluation (because a role change was identified and the user has requested dynamic PA adjustments)
    // 2) Current filament config index (to identify the PA model for the currently used filament and its extruder variant)
    // 3) mm3_per_mm value (to then multiply by the final model print speed after slowdown for cooling is applied)
    // 4) the current acceleration (to pass to the model for evaluation)
    // 5) whether this is an external perimeter (for future use)
    // 6) whether this segment is triggered because of a role change (to aid in calculation of average speed for the role)
    // This tag simplifies the creation of the gcode post processor while also keeping the feature decoupled from other tags.
    if (evaluate_adaptive_pa) {
        bool isOverhangPerimeter = (path.role() == erOverhangPerimeter);
        if (m_multi_flow_segment_path_average_mm3_per_mm > 0) {
            sprintf(buf, ";%sT%u MM3MM:%g ACCEL:%u BR:%d RC:%d OV:%d\n",
                    GCodeProcessor::reserved_tag(GCodeProcessor::ETags::PA_Change, m_writer.is_bbl_printers()).c_str(),
                    pa_config_index,
                    m_multi_flow_segment_path_average_mm3_per_mm,
                    acceleration_i,
                    ((path.role() == erBridgeInfill) ||(path.role() == erOverhangPerimeter)),
                    role_change,
                    isOverhangPerimeter);
            gcode += buf;
        } else if(_mm3_per_mm >0 ){ // Triggered when extruding a single segment path (like a line).
                                    // Check if mm3_mm value is greater than zero as the wipe before external perimeter
                                    // is a zero mm3_mm path to force de-retraction to happen and we dont want
                                    // to issue a zero flow PA change command for this
            sprintf(buf, ";%sT%u MM3MM:%g ACCEL:%u BR:%d RC:%d OV:%d\n",
                    GCodeProcessor::reserved_tag(GCodeProcessor::ETags::PA_Change, m_writer.is_bbl_printers()).c_str(),
                    pa_config_index,
                    _mm3_per_mm,
                    acceleration_i,
                    ((path.role() == erBridgeInfill) ||(path.role() == erOverhangPerimeter)),
                    role_change,
                    isOverhangPerimeter);
            gcode += buf;
        }
    }


    auto overhang_fan_threshold = FILAMENT_CONFIG(overhang_fan_threshold);
    auto enable_overhang_bridge_fan = FILAMENT_CONFIG(enable_overhang_bridge_fan);

    if (enable_overhang_bridge_fan &&
        (path.role() == erBridgeInfill || path.role() == erOverhangPerimeter ||
         (overhang_fan_threshold == Overhang_threshold_none && is_external_perimeter(path.role()))))
        path_overhang_fan_active = true;

    //    { "0%", Overhang_threshold_none },
    //    { "10%", Overhang_threshold_1_4 },
    //    { "25%", Overhang_threshold_2_4 },
    //    { "50%", Overhang_threshold_3_4 },
    //    { "75%", Overhang_threshold_4_4 },
    //    { "95%", Overhang_threshold_bridge }
    std::string comment;
    if (m_enable_cooling_markers) {
        comment = ";_EXTRUDE_SET_SPEED";
        if (is_external_perimeter(path.role()))
            comment += ";_EXTERNAL_PERIMETER";
    }

    // Change fan speed based on current extrusion role
    auto append_role_based_fan_marker = [this, &gcode](const ExtrusionRole role, const std::string_view& marker_prefix, const bool fan_on) {
        assert(m_enable_cooling_markers);

        if (fan_on) {
            // Orca: CoolingBuffer consumes role fan markers per layer, so continuing
            // role-based fan regions need a fresh START marker on each new layer.
            if (!m_is_role_based_fan_on[role] || m_role_based_fan_marker_layer[role] != m_layer_index) {
                gcode += ";";
                gcode += marker_prefix;
                gcode += "_FAN_START\n";
                m_is_role_based_fan_on[role] = true;
                m_role_based_fan_marker_layer[role] = m_layer_index;
            }
        } else {
            if (m_is_role_based_fan_on[role]) {
                gcode += ";";
                gcode += marker_prefix;
                gcode += "_FAN_END\n";
                m_is_role_based_fan_on[role] = false;
                m_role_based_fan_marker_layer[role] = -1;
            }
        }
    };
    auto apply_role_based_fan_speed = [
        &path, &append_role_based_fan_marker,
        supp_interface_fan_speed = FILAMENT_CONFIG(support_material_interface_fan_speed),
        ironing_fan_speed        = FILAMENT_CONFIG(ironing_fan_speed)
    ] {
        append_role_based_fan_marker(erSupportMaterialInterface, "_SUPP_INTERFACE"sv,
                                     supp_interface_fan_speed >= 0 && path.role() == erSupportMaterialInterface);
        append_role_based_fan_marker(erIroning, "_IRONING"sv,
                                     ironing_fan_speed >= 0 && path.role() == erIroning);
    };

    // Farthest-point timelapse inline hook. When the photo head reaches (within 0.5 mm of) the
    // farthest-from-camera point while extruding, take the snapshot in place (skip_pos_pick → M971 inline
    // photo, no travel). Early-returns unless the subsystem is enabled AND the farthest point is on the
    // photo head, so it is a no-op for every printer that leaves the toggle off.
    auto check_and_insert_timelapse = [this, &gcode](const Point &endpoint_scaled) {
        if (!m_farthest_point_timelapse.enabled || !m_farthest_point_timelapse.farthest_is_photo_head || m_farthest_point_timelapse.inserted_this_layer)
            return;
        // Inline M971 only when current extruder is the photo head; other nozzles may pass through nearby
        // coordinates but their physical position differs.
        if (!m_writer.filament() || get_extruder_id(m_writer.filament()->id()) != m_farthest_point_timelapse.most_used_extruder)
            return;
        // Compare in the global print frame to match farthest_gcode_pos, which is unscale(farthest_point)
        // without the per-extruder nozzle offset. Using point_to_gcode() here would subtract extruder_offset
        // on this side only, leaving a constant mismatch that could prevent the inline photo from ever
        // triggering on machines with a non-zero photo-head extruder_offset.
        Vec2d endpoint_mm = unscale(endpoint_scaled) + m_origin;
        if ((endpoint_mm - m_farthest_point_timelapse.farthest_gcode_pos).norm() >= 0.5)
            return;
        if (!m_print || !m_layer)
            return;
        std::string timelapse_gcode = generate_timelapse_gcode(*m_print, m_layer->print_z, m_farthest_point_timelapse.most_used_extruder,
                                                               &m_farthest_point_timelapse.layer_object_label_ids, &m_printed_objects, true);
        if (!timelapse_gcode.empty()) {
            gcode += timelapse_gcode;
            m_farthest_point_timelapse.inserted_this_layer = true;
        }
    };

    if (!requires_segmented_extrusion) {
        // F is mm per minute.
        if( (std::abs(writer().get_current_speed() - F) > EPSILON) || (std::abs(_mm3_per_mm - m_last_mm3_mm) > EPSILON) ){
            // ORCA: Adaptive PA code segment when adjusting PA within the same feature
            // There is a speed change coming out of an overhang region
            // or a flow change, so emit the flag to evaluate PA for the upcomming extrusion
            // Emit tag before new speed is set so the post processor reads the next speed immediately and uses it.
            // Dont emit tag if it has just already been emitted from a role change above
            if(_mm3_per_mm >0 && adaptive_pa_overhangs && !evaluate_adaptive_pa){
                if(writer().get_current_speed() > F){ // Ramping down speed - use overhang logic where the minimum speed is used between current and upcoming extrusion
                    if(m_config.gcode_comments){
                        sprintf(buf, "; Ramp down-non-variable\n");
                        gcode += buf;
                    }
                    sprintf(buf, ";%sT%u MM3MM:%g ACCEL:%u BR:%d RC:%d OV:%d\n",
                            GCodeProcessor::reserved_tag(GCodeProcessor::ETags::PA_Change, m_writer.is_bbl_printers()).c_str(),
                            pa_config_index,
                            _mm3_per_mm,
                            acceleration_i,
                            ((path.role() == erBridgeInfill) ||(path.role() == erOverhangPerimeter)),
                            1, // Force a dummy "role change" & "overhang perimeter" for the post processor, as, while technically it is not a role change,
                            // the properties of the extrusion in the overhang are different so it behaves similarly to a role
                            // change for the Adaptive PA post processor.
                            1);
                }else{ // Ramping up speed - use baseline logic where max speed is used between current and upcoming extrusion
                    if(m_config.gcode_comments){ 
                        sprintf(buf, "; Ramp up-non-variable\n");
                        gcode += buf;
                    }
                    sprintf(buf, ";%sT%u MM3MM:%g ACCEL:%u BR:%d RC:%d OV:%d\n",
                            GCodeProcessor::reserved_tag(GCodeProcessor::ETags::PA_Change, m_writer.is_bbl_printers()).c_str(),
                            pa_config_index,
                            _mm3_per_mm,
                            acceleration_i,
                            ((path.role() == erBridgeInfill) ||(path.role() == erOverhangPerimeter)),
                            1, // Force a dummy "role change" & "overhang perimeter" for the post processor, as, while technically it is not a role change,
                            // the properties of the extrusion in the overhang are different so it is technically similar to a role
                            // change for the Adaptive PA post processor.
                            0);
                }
                gcode += buf;
                m_last_mm3_mm = _mm3_per_mm;
            }
            // ORCA: End of adaptive PA code segment
        }
        
        m_writer.set_speed(gcode, F, "", comment);
        {
            if (m_enable_cooling_markers) {
                if (enable_overhang_bridge_fan) {
                    append_role_based_fan_marker(erOverhangPerimeter, "_OVERHANG"sv, path_overhang_fan_active);

                    // ORCA: Add support for separate internal bridge fan speed control
                    append_role_based_fan_marker(erInternalBridgeInfill, "_INTERNAL_BRIDGE"sv, path.role() == erInternalBridgeInfill);
                }

                apply_role_based_fan_speed();
            }
            // BBS: use G1 if not enable arc fitting or has no arc fitting result or in spiral_mode mode or we are doing sloped extrusion
            // Attention: G2 and G3 is not supported in spiral_mode mode
            if (m_config.enable_arc_fitting.value == ArcFittingMode::Disabled || path.polyline.fitting_result.empty() || m_config.spiral_mode || m_spiral_vase_layer || sloped != nullptr || path.z_contoured || this->should_disable_arc_fitting()) {
                double path_length = 0.;
                double total_length = sloped == nullptr ? 0. : path.polyline.length() * SCALING_FACTOR;
                double saved_z      = m_writer.get_position().z();

                size_t line_idx = 0;
                for (const Line3& line : path.polyline.lines()) {
                    // A line cut at a band edge above a belt is compensated as the line it was.
                    const double uncut_length = m_belt_uncut_line_lengths != nullptr ? (*m_belt_uncut_line_lengths)[line_idx] : 0.;
                    ++ line_idx;
                    std::string flow_description;
                    const double line_length = line.length() * SCALING_FACTOR;
                    if (line_length < EPSILON)
                        continue;
                    const bool has_overhang_profile = append_line_overhang(unscaled(line.a), unscaled(line.b));
                    path_length += line_length;
                    auto dE = e_per_mm * line_length;
                    if (_needSAFC(path)) {
                        auto oldE = dE;
                        dE = m_small_area_infill_flow_compensator->modify_flow(m_belt_uncut_line_lengths != nullptr ? uncut_length : line_length, dE, path.role());

                        if (m_config.gcode_comments && oldE > 0 && oldE != dE) {
                            flow_description = description + Slic3r::format(" | Old Flow Value: %0.5f Length: %0.5f",oldE, line_length);
                        }
                    }
                    tag_belt_band(line.midpoint());
                    if (path.z_contoured) {
                        // ZAA: Z anti-aliased extrusion with variable Z per point
                        Vec2d dest2d = this->point_to_gcode(line.b.to_point());
                        coordf_t z_diff = unscale_(line.b.z());

                        double extrusion_ratio = 1;
                        if (path.role() != erIroning) {
                            extrusion_ratio = (path.height + z_diff) / path.height;
                        }

                        double e = dE * extrusion_ratio;

                        double z = m_nominal_z + z_diff;
                        if (z < 0.1) {
                            throw RuntimeError("GCode: very low z");
                        }
                        m_writer.extrude_to_xyz(gcode, Vec3d(dest2d.x(), dest2d.y(), z), e,
                                                flow_description.empty() ? description : flow_description);

                    } else if (sloped == nullptr) {
                        // Normal extrusion
                        m_writer.extrude_to_xy(gcode,
                            this->point_to_gcode(line.b.to_point()),
                            dE,
                            flow_description.empty() ? description : flow_description, path.is_force_no_extrusion());
                    } else {
                        // Sloped extrusion
                        const auto [z_ratio, e_ratio] = sloped->interpolate(path_length / total_length);
                        Vec2d dest2d = this->point_to_gcode(line.b.to_point());
                        Vec3d dest3d(dest2d(0), dest2d(1), get_sloped_z(z_ratio));
                        m_writer.extrude_to_xyz(gcode,
                            dest3d,
                            dE * e_ratio,
                            flow_description.empty() ? description : flow_description, path.is_force_no_extrusion());
                    }
                    bind_overhang_profile(has_overhang_profile, GCodeProcessor::ETags::Overhang_Line_Apply);
                    check_and_insert_timelapse(line.b.to_point()); // Inline farthest-point snapshot
                }
            } else {
                // BBS: start to generate gcode from arc fitting data which includes line and arc
                const std::vector<PathFittingData>& fitting_result = path.polyline.fitting_result;
                for (size_t fitting_index = 0; fitting_index < fitting_result.size(); fitting_index++) {
                    std::string flow_description;
                    switch (fitting_result[fitting_index].path_type) {
                    case EMovePathType::Linear_move: {
                        size_t start_index = fitting_result[fitting_index].start_point_index;
                        size_t end_index = fitting_result[fitting_index].end_point_index;
                        for (size_t point_index = start_index + 1; point_index < end_index + 1; point_index++) {
                            flow_description.clear();
                            const Line line = Line(path.polyline.points[point_index - 1].to_point(), path.polyline.points[point_index].to_point());
                            const double line_length = line.length() * SCALING_FACTOR;
                            if (line_length < EPSILON)
                                continue;
                            const bool has_overhang_profile = append_line_overhang(
                                unscaled(path.polyline.points[point_index - 1]), unscaled(path.polyline.points[point_index]));
                            auto dE = e_per_mm * line_length;
                            if (_needSAFC(path)) {
                                auto oldE = dE;
                                dE = m_small_area_infill_flow_compensator->modify_flow(line_length, dE, path.role());

                                if (m_config.gcode_comments && oldE > 0 && oldE != dE) {
                                    flow_description = description + Slic3r::format(" | Old Flow Value: %0.5f Length: %0.5f",oldE, line_length);
                                }
                            }
                            m_writer.extrude_to_xy(gcode,
                                this->point_to_gcode(line.b),
                                dE,
                                flow_description.empty() ? description : flow_description, path.is_force_no_extrusion());
                            bind_overhang_profile(has_overhang_profile, GCodeProcessor::ETags::Overhang_Line_Apply);
                            check_and_insert_timelapse(line.b); // Inline farthest-point snapshot
                        }
                        break;
                    }
                    case EMovePathType::Arc_move_cw:
                    case EMovePathType::Arc_move_ccw: {
                        const ArcSegment& arc = fitting_result[fitting_index].arc_data;
                        const double arc_length = fitting_result[fitting_index].arc_data.length * SCALING_FACTOR;
                        if (arc_length < EPSILON)
                            continue;
                        bool has_overhang_arc_profile = false;
                        // Orca: Preserve G2/G3 verbatim, but sample the fitted geometry for local preview colors.
                        // A scalar maximum remains available to older readers and for constant profiles.
                        if (emit_move_overhangs) {
                            std::vector<float> profile;
                            if (can_estimate_metadata) {
                                const size_t intervals = size_t(std::clamp(std::ceil(arc_length / cell_length),
                                    1.0, double(GCodeProcessor::MAX_OVERHANG_PROFILE_SAMPLES - 1)));
                                profile = metadata_estimator.estimate_overhang_arc_percentages(
                                    arc, path.width, intervals, perimeter, outer_wall_tolerance);
                            }
                            has_overhang_arc_profile = append_overhang_profile(profile, GCodeProcessor::ETags::Overhang_Arc);
                        }
                        const Vec2d center_offset = this->point_to_gcode(arc.center) - this->point_to_gcode(arc.start_point);
                        auto dE = e_per_mm * arc_length;
                        if (_needSAFC(path)) {
                            auto oldE = dE;
                            dE = m_small_area_infill_flow_compensator->modify_flow(arc_length, dE, path.role());

                            if (m_config.gcode_comments && oldE > 0 && oldE != dE) {
                                flow_description = description + Slic3r::format(" | Old Flow Value: %0.5f Length: %0.5f",oldE, arc_length);
                            }
                        }
                        m_writer.extrude_arc_to_xy(gcode,
                            this->point_to_gcode(arc.end_point),
                            center_offset,
                            dE,
                            arc.direction == ArcDirection::Arc_Dir_CCW,
                            flow_description.empty() ? description : flow_description, path.is_force_no_extrusion());
                        // Bind the metadata to the arc even when ordinary comments are disabled.
                        bind_overhang_profile(has_overhang_arc_profile, GCodeProcessor::ETags::Overhang_Arc_Apply);
                        check_and_insert_timelapse(arc.end_point); // Inline farthest-point snapshot
                        break;
                    }
                    default:
                        // BBS: should never happen that a empty path_type has been stored
                        assert(0);
                        break;
                    }
                }
            }
        }
    } else {
        double last_set_speed = new_points[0].speed * 60.0;

        double total_length = 0;
        if (sloped != nullptr) {
            // Calculate total extrusion length
            Points3 p;
            p.reserve(new_points.size());
            std::transform(new_points.begin(), new_points.end(), std::back_inserter(p), [](const ProcessedPoint& pp) { return pp.p; });
            Polyline3 l(p);
            total_length = l.length() * SCALING_FACTOR;
        }
        m_writer.set_speed(gcode, last_set_speed, "", comment);
        Vec3d prev            = this->point_to_gcode_quantized(new_points[0].p);

        double path_length = 0.;
        for (size_t i = 1; i < new_points.size(); i++) {
            std::string flow_description;
            const ProcessedPoint &processed_point = new_points[i];
            const ProcessedPoint &pre_processed_point = new_points[i-1];
            Vec3d                 p                   = this->point_to_gcode_quantized(processed_point.p);
            tag_belt_band(Point3((pre_processed_point.p + processed_point.p) / 2));
            if (m_enable_cooling_markers) {
                if (enable_overhang_bridge_fan) {
                    // A point's overlap, like its speed, is that of the segment leaving it. The next segment has no
                    // say, or the fan would depend on which way the wall is printed.
                    const bool overhang_fan = overhang_fan_active(pre_processed_point.overlap, overhang_fan_threshold,
                                                                  path.role());
                    append_role_based_fan_marker(erOverhangPerimeter, "_OVERHANG"sv, overhang_fan);

                    // ORCA: Add support for separate internal bridge fan speed control
                    append_role_based_fan_marker(erInternalBridgeInfill, "_INTERNAL_BRIDGE"sv, path.role() == erInternalBridgeInfill);
                }

                apply_role_based_fan_speed();
            }

            const double line_length = (p - prev).norm();
            if(line_length < EPSILON)
                continue;
            // Orca: Sample the geometry itself, not the speed/fan overlap inflated for curled edges.
            const bool has_overhang_profile = append_line_overhang(unscaled(pre_processed_point.p), unscaled(processed_point.p));
            path_length += line_length;
            double new_speed = pre_processed_point.speed * 60.0;
            
            if ((std::abs(last_set_speed - new_speed) > EPSILON) || (std::abs(_mm3_per_mm - m_last_mm3_mm) > EPSILON)) {
                // ORCA: Adaptive PA code segment when adjusting PA within the same feature
                // There is a speed change or flow change so emit the flag to evaluate PA for the upcomming extrusion
                // Emit tag before new speed is set so the post processor reads the next speed immediately and uses it.
                if(_mm3_per_mm >0 && adaptive_pa_overhangs){
                    if(last_set_speed > new_speed){ // Ramping down speed - use overhang logic where the minimum speed is used between current and upcoming extrusion
                        if(m_config.gcode_comments) {
                            sprintf(buf, "; Ramp up-variable\n");
                            gcode += buf;
                        }
                        sprintf(buf, ";%sT%u MM3MM:%g ACCEL:%u BR:%d RC:%d OV:%d\n",
                                GCodeProcessor::reserved_tag(GCodeProcessor::ETags::PA_Change, m_writer.is_bbl_printers()).c_str(),
                                pa_config_index,
                                _mm3_per_mm,
                                acceleration_i,
                                ((path.role() == erBridgeInfill) ||(path.role() == erOverhangPerimeter)),
                                1, // Force a dummy "role change" & "overhang perimeter" for the post processor, as, while technically it is not a role change,
                                // the properties of the extrusion in the overhang are different so it is technically similar to a role
                                // change for the Adaptive PA post processor.
                                1);
                    }else{ // Ramping up speed - use baseline logic where max speed is used between current and upcoming extrusion
                        if(m_config.gcode_comments) {
                            sprintf(buf, "; Ramp down-variable\n");
                            gcode += buf;
                        }
                        sprintf(buf, ";%sT%u MM3MM:%g ACCEL:%u BR:%d RC:%d OV:%d\n",
                                GCodeProcessor::reserved_tag(GCodeProcessor::ETags::PA_Change, m_writer.is_bbl_printers()).c_str(),
                                pa_config_index,
                                _mm3_per_mm,
                                acceleration_i,
                                ((path.role() == erBridgeInfill) ||(path.role() == erOverhangPerimeter)),
                                1, // Force a dummy "role change" & "overhang perimeter" for the post processor, as, while technically it is not a role change,
                                // the properties of the extrusion in the overhang are different so it is technically similar to a role
                                // change for the Adaptive PA post processor.
                                0);
                    }
                    gcode += buf;
                    m_last_mm3_mm = _mm3_per_mm;
                }
            }// ORCA: End of adaptive PA code segment
            
            // Ignore small speed variations - emit speed change if the delta between current and new is greater than 60mm/min / 1mm/sec
            // Reset speed to F if delta to F is less than 1mm/sec
            if ((std::abs(last_set_speed - new_speed) > 60)) {
                m_writer.set_speed(gcode, new_speed, "", comment);
                last_set_speed = new_speed;
            } else if ((std::abs(F - new_speed) <= 60)) {
                m_writer.set_speed(gcode, F, "", comment);
                last_set_speed = F;
            }
            auto dE = e_per_mm * line_length;
            if (_needSAFC(path)) {
                auto oldE = dE;
                dE = m_small_area_infill_flow_compensator->modify_flow(line_length, dE, path.role());

                if (m_config.gcode_comments && oldE > 0 && oldE != dE) {
                    flow_description = description + Slic3r::format(" | Old Flow Value: %0.5f Length: %0.5f",oldE, line_length);
                }
            }
            if (path.z_contoured) {
                Vec2d    dest2d = p.head<2>();
                coordf_t z_diff = unscale_(processed_point.p.z());

                double extrusion_ratio = 1;
                if (path.role() != erIroning) {
                    extrusion_ratio = (path.height + z_diff) / path.height;
                }

                double e = dE * extrusion_ratio;

                double z = m_nominal_z + z_diff;
                if (z < 0.1) {
                    throw RuntimeError("GCode: very low z");
                }
                m_writer.extrude_to_xyz(gcode, Vec3d(dest2d.x(), dest2d.y(), z), e,
                                        flow_description.empty() ? description : flow_description);
            } else if (sloped == nullptr) {
                // Normal extrusion
                m_writer.extrude_to_xy(gcode, p.head<2>(), dE, flow_description.empty() ? description : flow_description);
            } else {
                // Sloped extrusion
                const auto [z_ratio, e_ratio] = sloped->interpolate(path_length / total_length);
                Vec3d dest3d(p(0), p(1), get_sloped_z(z_ratio));
                m_writer.extrude_to_xyz(gcode, dest3d, dE * e_ratio, flow_description.empty() ? description : flow_description);
            }

            bind_overhang_profile(has_overhang_profile, GCodeProcessor::ETags::Overhang_Line_Apply);
            // Inline farthest-point snapshot on the segmented emission path. Inert unless the
            // farthest-point subsystem is on, matching the other paths.
            check_and_insert_timelapse(processed_point.p.to_point());

            prev = p;

        }
    }
    if (m_enable_cooling_markers) {
            gcode += ";_EXTRUDE_END\n";
    }

    if (path.role() != ExtrusionRole::erGapFill) {
      m_last_notgapfill_extrusion_role = path.role();
    }

    this->set_last_pos(path.last_point());
    return gcode;
}

//Orca: get string name of extrusion role. used for change_extruder_role_gcode
std::string GCode::extrusion_role_to_string_for_parser(const ExtrusionRole & role)
{
    switch (role) {
        case erPerimeter: return "Perimeter";
        case erExternalPerimeter: return "ExternalPerimeter";
        case erOverhangPerimeter: return "OverhangPerimeter";
        case erInternalInfill: return "InternalInfill";
        case erSolidInfill: return "SolidInfill";
        case erTopSolidInfill: return "TopSolidInfill";
        case erBottomSurface: return "BottomSurface";
        case erBridgeInfill:
        case erInternalBridgeInfill: return "BridgeInfill";
        case erGapFill: return "GapFill";
        case erIroning: return "Ironing";
        case erSkirt: return "Skirt";
        case erBrim: return "Brim";
        case erSupportMaterial: return "SupportMaterial";
        case erSupportMaterialInterface: return "SupportMaterialInterface";
        case erSupportTransition: return "SupportTransition";
        case erWipeTower: return "WipeTower";
        case erCustom:
        case erMixed:
        case erCount:
        case erNone:
        default: return "Mixed";
    }
}

// Calculate the interpolated value for the current layer between start_value and end_value.
// Step > 0 splits the range into equal-width bands from first to last value (both inclusive).
// Step = 0 means gradual interpolation finishing at last value.
float GCode::interpolate_value_across_layers(float start_value, float end_value, float step) const
{
    float ratio;
    // ORCA-Belt: counter-rotated calibration objects stand on a support wedge,
    // so support-only layers below the object would stretch a layer-index
    // interpolation. Use the object's own Z span instead, so the value ramps
    // across the test geometry only.
    if (m_config.belt_printer.value && m_layer != nullptr && !m_layer->object()->layers().empty()) {
        const auto& layers = m_layer->object()->layers();
        // Skip empty ghost layers the grid may produce below the object.
        double z_min = layers.front()->print_z;
        for (const Layer* l : layers)
            if (!l->lslices.empty()) { z_min = l->print_z; break; }
        const double z_max = layers.back()->print_z;
        if (m_layer->print_z <= z_min + EPSILON || z_max - z_min <= EPSILON)
            return start_value;
        ratio = float(std::min(1.0, (m_layer->print_z - z_min) / (z_max - z_min)));
    } else if (m_layer_index <= 1) {
        return start_value;
    } else {
        ratio = m_layer_index / (m_layer_count - 1.f);
    }
    if (step > 0.f) {
        // Discrete equal-width bands. band is clamped to the last band so the result can't overshoot the range:
        // at the top layer ratio * n_bands == n_bands, which would otherwise index one band past the end.
        const int n_bands = std::lround(std::abs(end_value - start_value) / step) + 1;
        const int band    = std::min(n_bands - 1, static_cast<int>(ratio * n_bands));
        return start_value + (end_value >= start_value ? 1.f : -1.f) * band * step;
    }
    return start_value + ratio * (end_value - start_value);
}

std::string encodeBase64(uint64_t value)
{
    //Always use big endian mode
    uint8_t src[8];
    for (size_t i = 0; i < 8; i++)
        src[i] = (value >> (8 * i)) & 0xff;

    std::string dest;
    dest.resize(boost::beast::detail::base64::encoded_size(sizeof(src)));
    dest.resize(boost::beast::detail::base64::encode(&dest[0], src, sizeof(src)));
    return dest;
}

std::string GCode::_encode_label_ids_to_base64(std::vector<size_t> ids)
{
    assert(m_label_objects_ids.size() < 64);

    uint64_t bitset = 0;
    for (size_t id : ids) {
        auto index = std::lower_bound(m_label_objects_ids.begin(), m_label_objects_ids.end(), id);
        if (index != m_label_objects_ids.end() && *index == id)
            bitset |= (1ull << (index - m_label_objects_ids.begin()));
        else
            throw Slic3r::LogicError("Unknown label object id!");
    }
    if (bitset == 0)
        throw Slic3r::LogicError("Label object id error!");

    return encodeBase64(bitset);
}

// This method accepts &point in print coordinates.
std::string GCode::travel_to(const Point& point, ExtrusionRole role, std::string comment, double z/* = DBL_MAX*/)
{
    const std::optional<GCodeProcessor::PositionState> start_gcode_position =
        !m_exclusion_volume_travel_avoidance.empty() && !m_last_pos_defined &&
        !m_writer.is_current_position_clear() && m_pending_start_gcode_position.has_value() ?
        m_pending_start_gcode_position : std::nullopt;

    /*  Define the travel move as a line between current position and the taget point.
        This is expressed in print coordinates, so it will need to be translated by
        this->origin in order to get G-code coordinates.  */
    const Point travel_start = start_gcode_position ?
        this->gcode_to_point(to_2d(start_gcode_position->position)) : this->last_pos();
    Polyline travel { travel_start, point };

    // check whether a straight travel move would need retraction
    LiftType lift_type = LiftType::SpiralLift;
    bool needs_retraction = this->needs_retraction(travel, role, lift_type);
    // check whether wipe could be disabled without causing visible stringing
    bool could_be_wipe_disabled       = false;
    // Save state of use_external_mp_once for the case that will be needed to call twice m_avoid_crossing_perimeters.travel_to.
    const bool used_external_mp_once  = m_avoid_crossing_perimeters.used_external_mp_once();
    std::string gcode;
    bool exclusion_volume_travel_rerouted = false;

    const auto active_extruder_id = [this]() {
        if (m_writer.filament() == nullptr)
            return -1;
        const size_t id = m_writer.filament()->extruder_id();
        return id < m_config.nozzle_diameter.size() ? int(id) : -1;
    };
    const auto to_gcode_point = [this](const Point &local_point) {
        const Vec2d point = this->point_to_gcode(local_point);
        return Point(scale_(point.x()), scale_(point.y()));
    };
    const auto to_local_point = [this](const Point &gcode_point) {
        return this->gcode_to_point(unscaled(gcode_point));
    };
    const auto to_gcode_polyline = [&to_gcode_point](const Polyline &local_path) {
        Polyline result;
        result.points.reserve(local_path.points.size());
        for (const Point &local_point : local_path.points)
            result.append(to_gcode_point(local_point));
        return result;
    };
    const auto to_local_polyline = [&to_local_point](const Polyline &gcode_path) {
        Polyline result;
        result.points.reserve(gcode_path.points.size());
        for (const Point &gcode_point : gcode_path.points)
            result.append(to_local_point(gcode_point));
        return result;
    };
    const auto route_around_exclusion_volumes = [&](
        Polyline &path,
        const std::optional<double> &start_z_override,
        const bool include_planned_lift = false) {
        if (m_exclusion_volume_travel_avoidance.empty() || path.size() < 2)
            return false;

        const double target_z = z == DBL_MAX ? m_nominal_z : z;
        // A lifted nozzle travels at its lifted height, so the route is checked from there.
        double route_start_z = start_z_override.value_or(m_writer.get_position().z());
        double route_end_z = target_z;
        if (include_planned_lift) {
            const Vec2d destination_xy = this->point_to_gcode(path.back());
            std::tie(route_start_z, route_end_z) = m_writer.planned_travel_z(
                Vec3d(destination_xy.x(), destination_xy.y(), target_z),
                m_need_change_layer_lift_z);
        }
        const ExclusionVolumeTravelAvoidance::Result result =
            m_exclusion_volume_travel_avoidance.route(
                to_gcode_polyline(path),
                route_start_z,
                route_end_z,
                active_extruder_id());
        if (!result.rerouted())
            return false;

        path = to_local_polyline(result.path);
        return true;
    };

    // Orca: we don't need to optimize the Klipper as only set once
    double jerk_to_set = 0.0;
    unsigned int acceleration_to_set = 0;
    
    if (this->in_first_layer_phase()) {
        unsigned int initial_layer_travel_acceleration = m_config.get_abs_value_at("initial_layer_travel_acceleration", get_nozzle_config_index(m_writer.filament()->id()));
        double initial_layer_travel_jerk = m_config.get_abs_value_at("initial_layer_travel_jerk", get_nozzle_config_index(m_writer.filament()->id()));
    
        if (NOZZLE_CONFIG(default_acceleration) > 0 && initial_layer_travel_acceleration > 0) {
            acceleration_to_set = (unsigned int) floor(initial_layer_travel_acceleration + 0.5);
        }
        if (NOZZLE_CONFIG(default_jerk)> 0 && initial_layer_travel_jerk > 0) {
            jerk_to_set = initial_layer_travel_jerk;
        }
    } else { // ORCA: Handle short-travel acceleration and jerk for outer perimeters (if applicable)
        const bool is_short_travel = travel.length() < scale_(FILAMENT_CONFIG(retraction_minimum_travel));

        // Rack printers, as Bambu Studio: a short travel to an outer wall has its own acceleration.
        const double rack_short_travel_acceleration = m_config.handle_hotend_as_extruder.value ?
            m_config.travel_short_distance_acceleration.get_at(m_writer.filament()->extruder_id()) : 0.;
        if (NOZZLE_CONFIG(default_acceleration) > 0) {
            if (rack_short_travel_acceleration > 0 && is_short_travel && (role == erExternalPerimeter || role == erOverhangPerimeter)) {
                acceleration_to_set = (unsigned int) floor(rack_short_travel_acceleration + 0.5);
            } else if (role == erOverhangPerimeter && is_short_travel) {
                const double bridge_acceleration  = m_config.get_abs_value_at("bridge_acceleration", get_nozzle_config_index(m_writer.filament()->id()));

                if (bridge_acceleration > 0)
                    acceleration_to_set = (unsigned int) floor(bridge_acceleration + 0.5);
            } else if (role == erExternalPerimeter && is_short_travel) {
                if (NOZZLE_CONFIG(outer_wall_acceleration) > 0)
                    acceleration_to_set = (unsigned int) floor(NOZZLE_CONFIG(outer_wall_acceleration) + 0.5);
            } else {
                if (NOZZLE_CONFIG(travel_acceleration) > 0)
                    acceleration_to_set = (unsigned int) floor(NOZZLE_CONFIG(travel_acceleration) + 0.5);
            }
        }

        if (NOZZLE_CONFIG(default_jerk) > 0) {
            if ((role == erExternalPerimeter || role == erOverhangPerimeter) && is_short_travel) {
                if (NOZZLE_CONFIG(outer_wall_jerk) > 0)
                    jerk_to_set = NOZZLE_CONFIG(outer_wall_jerk);
            } else {
                if (NOZZLE_CONFIG(travel_jerk) > 0)
                    jerk_to_set = NOZZLE_CONFIG(travel_jerk);
            }
        }
    }
    
    if (m_writer.get_gcode_flavor() == gcfKlipper) {
        gcode += m_writer.set_accel_and_jerk(acceleration_to_set, jerk_to_set);
    } else {
        gcode += m_writer.set_travel_acceleration(acceleration_to_set);
        gcode += m_writer.set_jerk_xy(jerk_to_set);
    }

    // if a retraction would be needed, try to use reduce_crossing_wall to plan a
    // multi-hop travel path inside the configuration space
    if (m_config.reduce_crossing_wall
        && !m_avoid_crossing_perimeters.disabled_once()
        && m_layer != nullptr   // A brim apron layer has no Layer to avoid crossing
        && m_writer.is_current_position_clear())
        //BBS: don't generate detour travel paths when current position is unclea
    {
        travel = m_avoid_crossing_perimeters.travel_to(*this, point, &could_be_wipe_disabled);
        // check again whether the new travel path still needs a retraction
        needs_retraction = this->needs_retraction(travel, role, lift_type);
        //if (needs_retraction && m_layer_index > 1) exit(0);
    }

    const std::optional<double> start_gcode_z =
        start_gcode_position && start_gcode_position->has_known_z() ?
        std::optional<double>(start_gcode_position->position.z()) : std::nullopt;
    if (route_around_exclusion_volumes(travel, start_gcode_z)) {
        exclusion_volume_travel_rerouted = true;
        needs_retraction = this->needs_retraction(travel, role, lift_type);
    }

    // Re-allow reduce_crossing_wall for the next travel moves
    m_avoid_crossing_perimeters.reset_once_modifiers();

    // generate G-code for the travel move
    if (needs_retraction) {
        // ORCA: Fix scenario where wipe is disabled when avoid crossing perimeters was enabled even though a retraction move was performed.
        // This replicates the existing behaviour of always wiping when retracting
        /*if (m_config.reduce_crossing_wall && could_be_wipe_disabled)
            m_wipe.reset_path();*/

        Point last_post_before_retract = this->last_pos();
        gcode += this->retract(false, false, lift_type, false, role);
        // When "Wipe while retracting" is enabled, then extruder moves to another position, and travel from this position can cross perimeters.
        // Because of it, it is necessary to call avoid crossing perimeters again with new starting point after calling retraction()
        // FIXME Lukas H.: Try to predict if this second calling of avoid crossing perimeters will be needed or not. It could save computations.
        if (last_post_before_retract != this->last_pos()) {
            travel = Polyline { this->last_pos(), point };
            if (m_config.reduce_crossing_wall && m_layer != nullptr) { // Belt brim apron layers have no Layer.
                // If in the previous call of m_avoid_crossing_perimeters.travel_to was use_external_mp_once set to true restore this value for next call.
                if (used_external_mp_once)
                    m_avoid_crossing_perimeters.use_external_mp_once();
                travel = m_avoid_crossing_perimeters.travel_to(*this, point);
                // If state of use_external_mp_once was changed reset it to right value.
                if (used_external_mp_once)
                    m_avoid_crossing_perimeters.reset_once_modifiers();
            }
        }

        exclusion_volume_travel_rerouted =
            route_around_exclusion_volumes(travel, std::nullopt, true) ||
            (last_post_before_retract == this->last_pos() && exclusion_volume_travel_rerouted);
    } else {
        // Reset the wipe path when traveling, so one would not wipe along an old path.
        m_wipe.reset_path();
        // if (m_config.reduce_crossing_wall) {
        //     // If in the previous call of m_avoid_crossing_perimeters.travel_to was use_external_mp_once set to true restore this value for next call.
        //     if (used_external_mp_once) m_avoid_crossing_perimeters.use_external_mp_once();
        //     travel = m_avoid_crossing_perimeters.travel_to(*this, point);
        //     // If state of use_external_mp_once was changed reset it to right value.
        //     if (used_external_mp_once) m_avoid_crossing_perimeters.reset_once_modifiers();
        // }
    }


    // if needed, write the gcode_label_objects_end then gcode_label_objects_start
    m_writer.add_object_change_labels(gcode);

    // use G1 because we rely on paths being straight (G0 may make round paths)
    if (travel.size() >= 2) {
        // Orca: use `travel_to_xyz` to ensure we start at the correct z, in case we moved z in custom/filament change gcode
        if (false/*m_spiral_vase*/) {
            // No lazy z lift for spiral vase mode
            for (size_t i = 1; i < travel.size(); ++i) {
                gcode += m_writer.travel_to_xy(this->point_to_gcode(travel.points[i]), comment);
            }
        } else {
            const double target_z = z == DBL_MAX ? m_nominal_z : z;
            // A lifted nozzle keeps its height over the whole detour and descends only at the last
            // point, so it never sinks over the print.
            const bool stay_lifted = m_writer.get_zhop() > EPSILON && m_writer.get_position().z() > target_z + EPSILON;
            // A lift left pending by the retraction happens on the first leg, so that detour is lifted too.
            const Vec2d first2d = this->point_to_gcode(travel.points[1]);
            const bool lift_pending =
                m_writer.planned_travel_z(Vec3d(first2d.x(), first2d.y(), target_z), m_need_change_layer_lift_z).second > target_z + EPSILON;
            if (exclusion_volume_travel_rerouted && z != DBL_MAX && !stay_lifted && !lift_pending) {
                // Preserve the original sloped-Z move over the longer detour.
                // The router activates every volume touched by the complete Z
                // range, so this interpolation remains conservative.
                const double start_z = m_writer.get_position().z();
                const double total_length = std::max(travel.length(), 1.0);
                double traveled = 0.0;
                for (size_t i = 1; i < travel.size(); ++i) {
                    traveled += (travel.points[i] - travel.points[i - 1]).cast<double>().norm();
                    const Vec2d dest2d = this->point_to_gcode(travel.points[i]);
                    const Vec3d dest3d(
                        dest2d.x(),
                        dest2d.y(),
                        start_z + (z - start_z) * std::min(1.0, traveled / total_length));
                    gcode += m_writer.travel_to_xyz(dest3d, comment, i == 1 && m_need_change_layer_lift_z);
                    if (i == 1)
                        m_need_change_layer_lift_z = false;
                }
            } else {
                // Extra movements emitted by avoid_crossing_perimeters move to the layer height at the first point,
                // unless the nozzle stays lifted. The target Z is applied at the last point.
                const bool layer_z_first = travel.size() > 2 && !stay_lifted;
                for (size_t i = 1; i < travel.size(); ++i) {
                    const Vec2d dest2d = this->point_to_gcode(travel.points[i]);
                    if (i == 1 && layer_z_first) {
                        gcode += m_writer.travel_to_xyz(Vec3d(dest2d.x(), dest2d.y(), m_nominal_z), comment, m_need_change_layer_lift_z);
                        m_need_change_layer_lift_z = false;
                    } else if (i == travel.size() - 1 && (z != DBL_MAX || !layer_z_first)) {
                        gcode += m_writer.travel_to_xyz(Vec3d(dest2d.x(), dest2d.y(), target_z), comment, m_need_change_layer_lift_z);
                        m_need_change_layer_lift_z = false;
                    } else {
                        gcode += m_writer.travel_to_xy(dest2d, comment);
                    }
                }
            }
        }
        this->set_last_pos(travel.points.back());
    }

    return gcode;
}

//BBS
LiftType GCode::to_lift_type(ZHopType z_hop_types) {
    switch (z_hop_types)
    {
    case ZHopType::zhtNormal:
        return LiftType::NormalLift;
    case ZHopType::zhtSlope:
        return LiftType::SlopeLift;
    case ZHopType::zhtSpiral:
        return LiftType::SpiralLift;
    default:
        // if no corresponding lift type, use normal lift
        return LiftType::NormalLift;
    }
};

bool GCode::needs_retraction(const Polyline &travel, ExtrusionRole role, LiftType& lift_type)
{
    const bool leaving_external_perimeter = is_perimeter(m_last_processor_extrusion_role) && m_last_processor_extrusion_role != erPerimeter;
    // Orca: a short travel off the outer wall drags its hot end inward; retract_after_outer_wall ignores the threshold there.
    const bool force_after_outer_wall = m_retract_after_last_path && travel.length() > SCALED_EPSILON;
    if (!force_after_outer_wall && travel.length() < scale_(FILAMENT_CONFIG(retraction_minimum_travel))) {
        // skip retraction if the move is shorter than the configured threshold
        return false;
    }

    //BBS: input travel polyline must be in current plate coordinate system
    auto is_through_overhang = [this](const Polyline& travel) {
        BoundingBox travel_bbox = get_extents(travel);
        travel_bbox.inflated(1);
        travel_bbox.defined = true;

        // do not scale for z
        const float protect_z = 0.4;
        std::pair<float, float> z_range;
        z_range.second = m_layer ? m_layer->print_z : 0.f;
        z_range.first = std::max(0.f, z_range.second - protect_z);
        OverhangLayersCache &cache = m_overhang_layers_cache;
        if (!cache.valid || cache.z_min != z_range.first || cache.z_max != z_range.second) {
            cache.layers_of_objects.clear();
            cache.boundingBox_for_objects.clear();
            cache.idx_of_object_sorted = m_curr_print->layers_sorted_for_object(z_range.first, z_range.second, cache.layers_of_objects,
                                                                                cache.boundingBox_for_objects, cache.objects_instances_shift);
            for (LayerPtrs &layers : cache.layers_of_objects)
                std::sort(layers.begin(), layers.end(), [](auto left, auto right) { return left->loverhangs_bbox.area() > right->loverhangs_bbox.area();});
            cache.z_min = z_range.first;
            cache.z_max = z_range.second;
            cache.valid = true;
        }
        const std::vector<LayerPtrs>   &layers_of_objects       = cache.layers_of_objects;
        const std::vector<BoundingBox> &boundingBox_for_objects = cache.boundingBox_for_objects;
        const VecOfPoints              &objects_instances_shift = cache.objects_instances_shift;
        const std::vector<size_t>      &idx_of_object_sorted    = cache.idx_of_object_sorted;

        for (size_t idx : idx_of_object_sorted) {
            for (const Point & instance_shift : objects_instances_shift[idx]) {
                BoundingBox instance_bbox = boundingBox_for_objects[idx];
                if (!instance_bbox.defined)  //BBS: Don't need to check when bounding box of overhang area is empty(undefined)
                    continue;

                instance_bbox.offset(scale_(EPSILON));
                instance_bbox.translate(instance_shift.x(), instance_shift.y());
                if (!instance_bbox.overlap(travel_bbox))
                    continue;

                Polygons temp;
                temp.emplace_back(instance_bbox.polygon());
                if (intersection_pl(travel, temp).empty())
                    continue;

                for (const auto& layer : layers_of_objects[idx]) {
                    for (ExPolygon overhang : layer->loverhangs) {
                        overhang.translate(instance_shift);
                        BoundingBox bbox1 = get_extents(overhang);

                        if (!bbox1.overlap(travel_bbox))
                            continue;

                        if (intersection_pl(travel, overhang).empty())
                            continue;

                        return true;
                    }
                }
            }
        }
        return false;
    };

    float max_z_hop = 0.f;
    for (int i = 0; i < m_config.z_hop.size(); i++)
        max_z_hop = std::max(max_z_hop, (float)m_config.z_hop.get_at(i));
    float travel_len_thresh = scale_(max_z_hop / tan(this->writer().filament()->travel_slope()));
    float accum_len = 0.f;
    Polyline clipped_travel;

    clipped_travel.append(Polyline(travel.points[0], travel.points[1]));
    if (clipped_travel.length() > travel_len_thresh)
        clipped_travel.points.back() = clipped_travel.points.front()+(clipped_travel.points.back() - clipped_travel.points.front()) * (travel_len_thresh / clipped_travel.length());
    //BBS: translate to current plate coordinate system
    clipped_travel.translate(Point::new_scale(double(m_origin.x() - m_writer.get_xy_offset().x()), double(m_origin.y() - m_writer.get_xy_offset().y())));

    //BBS: force to retract when leave from external perimeter for a long travel
    //Better way is judging whether the travel move direction is same with last extrusion move.
    if (leaving_external_perimeter) {
        if (ZHopType(FILAMENT_CONFIG(z_hop_types)) == ZHopType::zhtAuto) {
            lift_type = is_through_overhang(clipped_travel) ? LiftType::SpiralLift : LiftType::SlopeLift;
        }
        else {
            lift_type = to_lift_type(ZHopType(FILAMENT_CONFIG(z_hop_types)));
        }
        return true;
    }

    if (role == erSupportMaterial || role == erSupportTransition) {
        const SupportLayer* support_layer = dynamic_cast<const SupportLayer*>(m_layer);
        //FIXME support_layer->support_islands.contains should use some search structure!
        if (support_layer != NULL)
            // skip retraction if this is a travel move inside a support material island
            //FIXME not retracting over a long path may cause oozing, which in turn may result in missing material
            // at the end of the extrusion path!
            for (const ExPolygon& support_island : support_layer->support_islands)
                if (support_island.contains(travel))
                    return false;
        //reduce the retractions in lightning infills for tree support
        if (support_layer != NULL && support_layer->support_type==stInnerTree)
            for (auto &area : support_layer->base_areas)
                if (area.contains(travel))
                    return false;
    }
    //BBS: need retract when long moving to print perimeter to avoid dropping of material
    if (!is_perimeter(role) && m_config.reduce_infill_retraction && m_layer != nullptr &&
        m_config.sparse_infill_density.value > 0 && m_retract_when_crossing_perimeters.travel_inside_internal_regions(*m_layer, travel))
        // Skip retraction if travel is contained in an internal slice *and*
        // internal infill is enabled (so that stringing is entirely not visible).
        //FIXME any_internal_region_slice_contains() is potentionally very slow, it shall test for the bounding boxes first.
        return false;

    // retract if reduce_infill_retraction is disabled or doesn't apply when role is perimeter
    if (ZHopType(FILAMENT_CONFIG(z_hop_types)) == ZHopType::zhtAuto) {
        lift_type = is_through_overhang(clipped_travel) ? LiftType::SpiralLift : LiftType::SlopeLift;
    }
    else {
        lift_type = to_lift_type(ZHopType(FILAMENT_CONFIG(z_hop_types)));
    }
    return true;
}

std::string GCode::retract(bool toolchange, bool is_last_retraction, LiftType lift_type, bool apply_instantly, ExtrusionRole role)
{
    std::string gcode;

    if (m_writer.filament() == nullptr)
        return gcode;

    // wipe (if it's enabled for this extruder and we have a stored wipe path and no-zero wipe distance)
    const bool wiped = FILAMENT_CONFIG(wipe) && m_wipe.has_path() && scale_(FILAMENT_CONFIG(wipe_distance)) > SCALED_EPSILON;
    if (wiped) {
        Wipe::RetractionValues wipeRetractions = m_wipe.calculateWipeRetractionLengths(*this, toolchange);
        gcode += toolchange ? m_writer.retract_for_toolchange(true, wipeRetractions.retraction_length_before_wipe) :
                              m_writer.retract(true, wipeRetractions.retraction_length_before_wipe);
        const unsigned int acceleration_before_wipe = m_writer.last_acceleration();
        gcode += m_wipe.wipe(*this, wipeRetractions.retraction_length_during_wipe, toolchange, is_last_retraction);
        // Rack printers: the wipe changed the acceleration (see Wipe::wipe()), so finish the retraction as Bambu
        // Studio does and return to the acceleration of the travel that follows.
        if (m_config.handle_hotend_as_extruder.value && !toolchange && m_writer.last_acceleration() != acceleration_before_wipe) {
            gcode += m_writer.retract();
            gcode += m_writer.set_travel_acceleration(acceleration_before_wipe);
        }

        // Orca: wipeRetractions.retraction_length_after_wipe is not being used explicitly,
        // the remaining retraction after wipe is handled by the subsequent m_writer.retract() call
    }

    /*  The parent class will decide whether we need to perform an actual retraction
        (the extruder might be already retracted fully or partially). We call these
        methods even if we performed wipe, since this will ensure the entire retraction
        length is honored in case wipe path was too short.  */
    // Hilbert curve surfaces skip the retraction of a travel, but not a toolchange's, nor the rest of one a wipe has started.
    if (wiped || toolchange ||
        ((!this->on_first_layer()  || this->config().bottom_surface_pattern != InfillPattern::ipHilbertCurve) &&
	     (role != erTopSolidInfill || this->config().top_surface_pattern    != InfillPattern::ipHilbertCurve)))
        gcode += toolchange ? m_writer.retract_for_toolchange() : m_writer.retract();

    gcode += m_writer.reset_e();
    // Orca: check if should + can lift (roughly from SuperSlicer)
    RetractLiftEnforceType retract_lift_type = RetractLiftEnforceType(FILAMENT_CONFIG(retract_lift_enforce));

    bool needs_lift = toolchange
        || m_writer.filament()->retraction_length() > 0
        || m_config.use_firmware_retraction;

    bool last_fill_extrusion_role_top_infill = (this->m_last_notgapfill_extrusion_role == ExtrusionRole::erTopSolidInfill || this->m_last_notgapfill_extrusion_role == ExtrusionRole::erIroning);

    // assume we can lift on retraction; conditions left explicit 
    bool can_lift = true;

    if (retract_lift_type == RetractLiftEnforceType::rletAllSurfaces) {
        can_lift = true;
    }
    else if (this->m_layer_index == 0 && (retract_lift_type == RetractLiftEnforceType::rletBottomOnly || retract_lift_type == RetractLiftEnforceType::rletTopAndBottom)) {
        can_lift = true;
    }
    else if (retract_lift_type == RetractLiftEnforceType::rletTopOnly || retract_lift_type == RetractLiftEnforceType::rletTopAndBottom) {
        can_lift = last_fill_extrusion_role_top_infill;
    }
    else {
        can_lift = false;
    }

    if (needs_lift && can_lift) {
        if (apply_instantly)
            gcode += m_writer.eager_lift(lift_type);
        else
            gcode += m_writer.lazy_lift(lift_type, m_spiral_vase != nullptr);
    }

    return gcode;
}

void GCode::update_layer_related_config(int layer_id){
    auto group_result = m_print->get_layered_nozzle_group_result();
    // Orca: defensive — with no published group result the statically applied config maps stay
    // authoritative.
    if(!group_result)
        return;

    auto extruder_map = group_result->get_extruder_map(false,layer_id);
    auto volume_map = group_result->get_volume_map(layer_id);
    auto nozzle_map = group_result->get_nozzle_map(layer_id);

    m_config.filament_map.values = extruder_map;
    m_config.filament_volume_map.values = volume_map;
    m_config.filament_nozzle_map.values = nozzle_map;

    m_writer.config.filament_map.values = extruder_map;
    m_writer.config.filament_volume_map.values = volume_map;
    m_writer.config.filament_nozzle_map.values = nozzle_map;

}

void GCode::update_placeholder_parser_with_variant_params()
{
    if (!m_print)
        return;

    size_t num_filaments = m_config.filament_type.values.size();
    if (num_filaments == 0)
        return;

    // Helper: remap config arrays from variant index space to filament_id index space.
    // After remapping, gcode templates can use param[filament_id] directly.
    std::vector<size_t> config_index(num_filaments);
    for (size_t i = 0; i < num_filaments; ++i)
        config_index[i] = get_filament_config_index(i);
    auto remap_by_filament = [&](const auto &src) {
        std::decay_t<decltype(src.values)> dst(num_filaments);
        for (size_t i = 0; i < num_filaments; ++i)
            dst[i] = src.get_at(config_index[i]);
        return dst;
    };

    // --- filament_options_with_variant: gcode indexes by filament_id ---
    this->placeholder_parser().set("filament_max_volumetric_speed",       new ConfigOptionFloats(remap_by_filament(m_config.filament_max_volumetric_speed)));
    this->placeholder_parser().set("filament_pre_cooling_temperature",    new ConfigOptionInts(remap_by_filament(m_config.filament_pre_cooling_temperature)));
    this->placeholder_parser().set("filament_pre_cooling_temperature_nc", new ConfigOptionInts(remap_by_filament(m_config.filament_pre_cooling_temperature_nc)));
    this->placeholder_parser().set("filament_cooling_before_tower",       new ConfigOptionFloats(remap_by_filament(m_config.filament_cooling_before_tower)));
    this->placeholder_parser().set("nozzle_temperature_initial_layer",    new ConfigOptionInts(remap_by_filament(m_config.nozzle_temperature_initial_layer)));
    this->placeholder_parser().set("nozzle_temperature",                  new ConfigOptionInts(remap_by_filament(m_config.nozzle_temperature)));
    // first_layer_temperature is a legacy alias of nozzle_temperature_initial_layer
    this->placeholder_parser().set("first_layer_temperature",             new ConfigOptionInts(remap_by_filament(m_config.nozzle_temperature_initial_layer)));
    this->placeholder_parser().set("pressure_advance",                    new ConfigOptionFloats(remap_by_filament(m_config.pressure_advance)));
    this->placeholder_parser().set("enable_pressure_advance",             new ConfigOptionBools(remap_by_filament(m_config.enable_pressure_advance)));
    this->placeholder_parser().set("fan_min_speed",                       new ConfigOptionFloats(remap_by_filament(m_config.fan_min_speed)));
    this->placeholder_parser().set("fan_max_speed",                       new ConfigOptionFloats(remap_by_filament(m_config.fan_max_speed)));
    this->placeholder_parser().set("additional_cooling_fan_speed",        new ConfigOptionInts(remap_by_filament(m_config.additional_cooling_fan_speed)));
    this->placeholder_parser().set("filament_minimal_purge_on_wipe_tower", new ConfigOptionFloats(remap_by_filament(m_config.filament_minimal_purge_on_wipe_tower)));
    this->placeholder_parser().set("filament_multitool_ramming",          new ConfigOptionBools(remap_by_filament(m_config.filament_multitool_ramming)));
    this->placeholder_parser().set("filament_multitool_ramming_volume",   new ConfigOptionFloats(remap_by_filament(m_config.filament_multitool_ramming_volume)));
    this->placeholder_parser().set("filament_multitool_ramming_flow",     new ConfigOptionFloats(remap_by_filament(m_config.filament_multitool_ramming_flow)));
    this->placeholder_parser().set("nozzle_temperature_range_low",        new ConfigOptionInts(remap_by_filament(m_config.nozzle_temperature_range_low)));
    const auto nozzle_temperature_range_high = remap_by_filament(m_config.nozzle_temperature_range_high);
    this->placeholder_parser().set("nozzle_temperature_range_high",       new ConfigOptionInts(nozzle_temperature_range_high));

    // --- printer_options_with_variant_1: in m_config these are already merged as filament-indexed ---
    this->placeholder_parser().set("retraction_distances_when_cut",       new ConfigOptionFloats(remap_by_filament(m_config.retraction_distances_when_cut)));
    // hotend_cooling_rate / hotend_heating_rate: gcode uses [filament_map[x]-1] (extruder_id), no remap needed

    // --- filament_map: per-layer dynamic, sync from m_config to placeholder_parser ---
    this->placeholder_parser().set("filament_map", new ConfigOptionInts(m_config.filament_map));

    // --- flush_volumetric_speeds / flush_temperatures: derived with fallback ---
    {
        // Fast purge mode uses filament_flush_temp_fast; Default is inert.
        bool use_fast_flush = m_config.prime_volume_mode == PrimeVolumeMode::pvmFast;
        auto flush_v_speed  = remap_by_filament(m_config.filament_flush_volumetric_speed);
        auto filament_max_v = remap_by_filament(m_config.filament_max_volumetric_speed);
        auto flush_temps    = remap_by_filament(use_fast_flush ? m_config.filament_flush_temp_fast
                                                               : m_config.filament_flush_temp);
        for (size_t i = 0; i < num_filaments; ++i) {
            if (flush_v_speed[i] == 0)
                flush_v_speed[i] = filament_max_v[i];
            if (flush_temps[i] == 0)
                flush_temps[i] = nozzle_temperature_range_high[i];
        }
        this->placeholder_parser().set("flush_volumetric_speeds", new ConfigOptionFloats(flush_v_speed));
        this->placeholder_parser().set("flush_temperatures",      new ConfigOptionInts(flush_temps));
    }
}

void GCode::record_rack_nozzle_filament(int filament_id)
{
    if (filament_id < 0 || !m_print->topology()->has_nozzle_rack())
        return;
    const auto group_result = m_print->get_layered_nozzle_group_result();
    if (!group_result)
        return;
    if (const auto nozzle = group_result->get_nozzle_for_filament(filament_id, m_layer_index))
        m_rack_nozzle_status.set_nozzle_status(nozzle->group_id, filament_id, nozzle->extruder_id);
}

std::string GCode::set_extruder(unsigned int new_filament_id, double print_z, bool by_object, int toolchange_temp_override, bool defer_temp_wait)
{
    int new_extruder_id = get_extruder_id(new_filament_id);
    if (!m_writer.need_toolchange(new_filament_id))
        return "";
    // Orca: the tool that printed the outer wall retracts for the tool change; the next tool did not print it.
    m_retract_after_last_path = false;

    const std::optional<ToolchangePositionState> position_before_toolchange =
        this->capture_toolchange_position();

    // if we are running a single-extruder setup, just set the extruder and return nothing
    if (!m_writer.multiple_extruders) {
        this->placeholder_parser().set("current_extruder", new_filament_id);
        // Orca: keep the global current-tool identity coherent even on the single-extruder path (see append_tcr).
        this->placeholder_parser().set("current_filament_id", (int) new_filament_id);
        this->placeholder_parser().set("current_extruder_id", new_extruder_id);
        this->placeholder_parser().set("current_nozzle_id",
            nozzle_id_for_gcode_placeholder(m_print->get_layered_nozzle_group_result(), (int) new_filament_id, new_extruder_id, m_layer_index));
        this->placeholder_parser().set("current_hotend",
            hotend_id_for_gcode_placeholder(m_print->get_layered_nozzle_group_result(), m_print->is_BBL_printer(), (int) new_filament_id,
                                            new_extruder_id, m_layer_index));
        {
            size_t fi = get_filament_config_index(new_filament_id);
            this->placeholder_parser().set("retraction_distance_when_ec", m_config.retraction_distances_when_ec.get_at(fi));
            this->placeholder_parser().set("long_retraction_when_ec", m_config.long_retractions_when_ec.get_at(fi));
        }

        std::string gcode;

        // Same suppression as the long multi-extruder path: at print-start in IMEX
        // parallel modes the user's mode_gcode + machine_start_gcode is responsible
        // for tool selection, so the slicer's bare T<n> would be a duplicate. Mid-
        // print toolchanges (count > 1) emit normally — Print::validate() blocks
        // multi-color in configurations where mid-print T<n> wouldn't make sense
        // (see imex_multicolor_block_reason).
        const std::string toolchange_command = m_writer.toolchange(new_filament_id, new_extruder_id);
        const bool emit_toolchange = !toolchange_command.empty() && !imex_suppresses_bare_toolchange(m_imex_parallel_mode, m_toolchange_count);
        if (emit_toolchange)
            gcode += toolchange_command;
        if (Extruder *fil = m_writer.filament())
            fil->set_config_index((int)get_filament_config_index((int)fil->id()));
        // Firmware can change the temperature on a T command, so set it again here, as the multi-extruder path below does.
        if (emit_toolchange && m_config.single_extruder_multi_material && !m_config.enable_prime_tower) {
            size_t new_fi = get_filament_config_index(new_filament_id);
            int temp = ((m_config.multi_nozzle_diameter_mode.value ? this->filament_in_first_layer_phase((unsigned int) new_filament_id) : m_layer_index <= 0) ? m_config.nozzle_temperature_initial_layer.get_at(new_fi) :
                                             m_config.nozzle_temperature.get_at(new_fi));
            gcode += m_writer.set_temperature(temp, false);
        }

        // Append the filament start G-code.
        const std::string &filament_start_gcode = m_config.filament_start_gcode.get_at(new_filament_id);
        if (! filament_start_gcode.empty()) {
            // Process the filament_start_gcode for the filament.
            DynamicConfig config;
            config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
            config.set_key_value("layer_z", new ConfigOptionFloat(this->writer().get_position().z() - m_config.z_offset.value));
            config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
            config.set_key_value("filament_extruder_id", new ConfigOptionInt(int(new_filament_id)));
            {
                size_t fi = get_filament_config_index(new_filament_id);
                config.set_key_value("retraction_distance_when_cut",
                                     new ConfigOptionFloat(m_config.retraction_distances_when_cut.get_at(fi)));
                config.set_key_value("long_retraction_when_cut", new ConfigOptionBool(m_config.long_retractions_when_cut.get_at(fi)));
            }

            gcode += this->placeholder_parser_process("filament_start_gcode", filament_start_gcode, new_filament_id, &config);
            check_add_eol(gcode);
        }
        // In IMEX parallel modes each carriage needs an explicit tool address. In primary
        // mode, and on a non-IMEX printer, imex_pem_tool_for() returns -1 and the qualifier
        // is omitted, because regular tool changes already handle PA there.
        gcode += set_filament_pressure_advance(new_filament_id,
            imex_pem_tool_for((int) new_filament_id, m_imex_parallel_mode, m_config.physical_extruder_map));

        if (position_before_toolchange)
            this->synchronize_toolchange_position(*position_before_toolchange, gcode);
        return gcode;
    }

    // BBS. Should be placed before retract.
    m_toolchange_count++;

    // prepend retraction on the current extruder
    std::string gcode = this->retract(true, false);

    // Always reset the extrusion path, even if the tool change retract is set to zero.
    m_wipe.reset_path();

    // BBS: insert skip object label before change filament while by object
    if (by_object)
        m_writer.add_object_change_labels(gcode);

    bool add_change_filament_624 = false;
    if (m_writer.filament() != nullptr) {
        // Process the custom filament_end_gcode. set_extruder() is only called if there is no wipe tower
        // so it should not be injected twice.
        unsigned int        old_filament_id = m_writer.filament()->id();
        const std::string  &filament_end_gcode  = m_config.filament_end_gcode.get_at(old_filament_id);
        if (! filament_end_gcode.empty()) {
            DynamicConfig config;
            config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
            config.set_key_value("layer_z",   new ConfigOptionFloat(m_writer.get_position().z() - m_config.z_offset.value));
            config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
            config.set_key_value("filament_extruder_id", new ConfigOptionInt(int(get_extruder_id(old_filament_id))));
            if (!m_filament_instances_code.empty()) {
                gcode += ("M624 " + m_filament_instances_code + "\n");
                m_filament_instances_code = "";
                add_change_filament_624   = true;
            }
            gcode += placeholder_parser_process("filament_end_gcode", filament_end_gcode, old_filament_id, &config);
            check_add_eol(gcode);
        }
    }


    // If ooze prevention is enabled, park current extruder in the nearest
    // standby point and set it to the standby temperature.
    //
    // Same-physical short-circuit: on an IMEX printer, skip the standby cool-down when the
    // old and new filament both route to the same physical extruder via physical_extruder_map
    // (AFC/MMU lane swaps where the active heater stays selected and only the lane changes).
    // The cool-down → re-heat round trip is pointless there — same nozzle, same heater, just a
    // different filament feeding it. post_toolchange below still emits M109 to the new
    // filament's print temp, so per-lane temperature differences are still handled.
    //
    // Gated on is_imex so ooze prevention behaves exactly as upstream on every other printer.
    // 73 shipping profiles enable it by default (Snapmaker, Flashforge, Prusa and others) and
    // none of them are asking for this optimisation.
    auto same_physical_extruder = [&](int a, int b) {
        if (!m_config.is_imex.value)
            return false;
        const auto& pem = m_config.physical_extruder_map.values;
        return !pem.empty() && a >= 0 && b >= 0
            && a < (int)pem.size() && b < (int)pem.size()
            && pem[a] == pem[b];
    };
    // Ooze prevention does not cool a toolhead that only changes between filaments of its own.
    const bool toolhead_changes_filament_only = m_writer.filament() != nullptr && m_print != nullptr && m_print->flushes_per_toolhead()
        && int(m_writer.filament()->extruder_id()) == new_extruder_id;
    if (m_ooze_prevention.enable && m_writer.filament() != nullptr
        && !same_physical_extruder(m_writer.filament()->id(), (int)new_filament_id) && !toolhead_changes_filament_only)
        gcode += m_ooze_prevention.pre_toolchange(*this);

    // BBS
    // Per-variant filament arrays can hold one column per variant a filament uses under a
    // per-layer nozzle grouping; resolve the column instead of indexing by the filament id.
    size_t new_fi = get_filament_config_index((int)new_filament_id);
    float new_retract_length = m_config.retraction_length.get_at(new_fi);
    float new_retract_length_toolchange = m_config.retract_length_toolchange.get_at(new_fi);
    int new_filament_temp = this->filament_in_first_layer_phase((unsigned int) new_filament_id) ? m_config.nozzle_temperature_initial_layer.get_at(new_fi) : m_config.nozzle_temperature.get_at(new_fi);
    // BBS: if print_z == 0 use first layer temperature
    if (abs(print_z) < EPSILON)
        new_filament_temp = m_config.nozzle_temperature_initial_layer.get_at(new_fi);
    if (toolchange_temp_override > 0)
        new_filament_temp = toolchange_temp_override;

    // With wait_for_temp_on_wipe_tower the blocking M109 is deferred to the wipe tower, so raise
    // the incoming filament's target here — ahead of the tool change rather than after it — and
    // let the heat-up overlap the change itself as well as the travel to the tower. The command
    // always carries an explicit tool index (the option is off for single extruder MM, so the
    // writer emits one), leaving the outgoing filament that pre_toolchange just dropped to its
    // standby temperature alone. nozzle_temperature == 0 means "use the first layer temperature".
    if (defer_temp_wait) {
        // Target what the tower will wait on. It waits on the first layer temperature not only on
        // the first layer but also while priming, which runs before any layer is set: there
        // on_first_layer() is false and print_z is the initial layer height, so neither test above
        // catches it. nozzle_temperature == 0 means "use the first layer temperature" as well.
        int preheat_temp = new_filament_temp;
        if (toolchange_temp_override <= 0 && (m_layer == nullptr || preheat_temp <= 0))
            preheat_temp = m_config.nozzle_temperature_initial_layer.get_at(new_fi);
        if (preheat_temp > 0)
            gcode += m_writer.set_temperature(preheat_temp, false, new_filament_id);
    }

    Vec3d nozzle_pos = m_writer.get_position();
    float old_retract_length, old_retract_length_toolchange, wipe_volume;
    int old_filament_temp, old_filament_e_feedrate;

    float filament_area = float((M_PI / 4.f) * pow(m_config.filament_diameter.get_at(new_filament_id), 2));
    // Flush volume for a toolhead whose filament from before the print is unknown.
    auto flush_volume_from_unknown_filament = [&]() -> float {
        if (m_print == nullptr || !m_print->flushes_per_toolhead())
            return 0.f;
        return float(lane_flush_volume_from_unknown_filament(m_config, new_extruder_id, new_filament_id));
    };

    //BBS: add handling for filament change in start gcode
    int old_filament_id = -1;
    int old_extruder_id = -1;
    if (m_writer.filament() != nullptr || m_start_gcode_filament != -1) {
        std::vector<float> flush_matrix(cast<float>(get_flush_volumes_matrix(m_config.flush_volumes_matrix.values, new_extruder_id, m_config.nozzle_diameter.values.size())));
        const unsigned int number_of_extruders = (unsigned int) (m_config.filament_colour.values.size()); // if is multi_extruder only use the fist extruder matrix
        if (m_writer.filament() != nullptr)
            assert(m_writer.filament()->id() < number_of_extruders);
        else
            assert(m_start_gcode_filament < number_of_extruders);

        old_filament_id = m_writer.filament() != nullptr ? m_writer.filament()->id() : m_start_gcode_filament;
        old_extruder_id = m_writer.filament() != nullptr ? m_writer.filament()->extruder_id() : get_extruder_id(m_start_gcode_filament);

        // Resolving the old filament at the current layer is safe: the per-layer nozzle maps are
        // gap-filled carry-forward, so its current-layer column matches the nozzle it occupies.
        size_t old_fi = get_filament_config_index(old_filament_id);
        old_retract_length = m_config.retraction_length.get_at(old_fi);
        old_retract_length_toolchange = m_config.retract_length_toolchange.get_at(old_fi);
        old_filament_temp = this->filament_in_first_layer_phase((unsigned int) old_filament_id)? m_config.nozzle_temperature_initial_layer.get_at(old_fi) : m_config.nozzle_temperature.get_at(old_fi);

        //During the filament change, the extruder will extrude an extra length of grab_length for the corresponding detection, so the purge can reduce this length.
        float grab_purge_volume = m_config.grab_length.get_at(new_extruder_id) * 2.4;
        // On a printer with a hotend rack, each hotend keeps the filament it printed last, also while it is on the
        // rack. A change to another hotend, on the same toolhead or another one, flushes from the filament in the
        // incoming hotend: none when that hotend is empty or still holds this filament.
        const auto rack_group_result = m_print->topology()->has_nozzle_rack() ? m_print->get_layered_nozzle_group_result() : nullptr;
        if (rack_group_result && m_writer.filament() == nullptr)
            // The start G-code loaded this filament.
            this->record_rack_nozzle_filament(old_filament_id);
        const bool rack_hotend_change = rack_group_result &&
            !rack_group_result->are_filaments_same_nozzle(old_filament_id, (int) new_filament_id, m_layer_index);
        if (rack_hotend_change) {
            const int new_nozzle_id         = rack_group_result->get_nozzle_id((int) new_filament_id, m_layer_index);
            const int filament_in_nozzle_id = m_rack_nozzle_status.get_filament_in_nozzle(new_nozzle_id);
            if (m_rack_nozzle_status.is_nozzle_empty(new_nozzle_id) || filament_in_nozzle_id < 0)
                wipe_volume = 0;
            else {
                size_t flush_idx = size_t(filament_in_nozzle_id) * number_of_extruders + new_filament_id;
                wipe_volume = flush_idx < flush_matrix.size() ? flush_matrix[flush_idx] : 0.f;
                wipe_volume *= m_config.flush_multiplier.get_at(new_extruder_id);
            }
        }
        else if (old_extruder_id != new_extruder_id) {
            //calc flush volume between the same extruder id
            int old_filament_id_in_new_extruder = m_writer.filament(new_extruder_id) != nullptr ? m_writer.filament(new_extruder_id)->id() : -1;
            if (old_filament_id_in_new_extruder == -1)
                wipe_volume = flush_volume_from_unknown_filament();
            else {
                size_t flush_idx = size_t(old_filament_id_in_new_extruder) * number_of_extruders + new_filament_id;
                wipe_volume = flush_idx < flush_matrix.size() ? flush_matrix[flush_idx] : 0.f;
                wipe_volume *= m_config.flush_multiplier.get_at(new_extruder_id);
            }
        }
        else {
            size_t flush_idx = size_t(old_filament_id) * number_of_extruders + new_filament_id;
            wipe_volume = flush_idx < flush_matrix.size() ? flush_matrix[flush_idx] : 0.f;
            wipe_volume *= m_config.flush_multiplier.get_at(new_extruder_id);  // if is multi_extruder only use the fist extruder matrix
        }
        wipe_volume = std::max(0.f, wipe_volume-grab_purge_volume);

        old_filament_e_feedrate = (int) (60.0 * m_config.filament_max_volumetric_speed.get_at(old_fi) / filament_area);
        old_filament_e_feedrate = old_filament_e_feedrate == 0 ? 100 : old_filament_e_feedrate;
        //BBS: must clean m_start_gcode_filament
        m_start_gcode_filament = -1;
    } else {
        old_retract_length = 0.f;
        old_retract_length_toolchange = 0.f;
        old_filament_temp = 0;
        // The first tool of the print.
        wipe_volume = std::max(0.f, flush_volume_from_unknown_filament() - float(m_config.grab_length.get_at(new_extruder_id) * 2.4));
        old_filament_e_feedrate = 200;
    }
    this->record_rack_nozzle_filament((int) new_filament_id);
    float wipe_length = wipe_volume / filament_area;
    int new_filament_e_feedrate = (int)(60.0 * m_config.filament_max_volumetric_speed.get_at(new_fi) / filament_area);
    new_filament_e_feedrate = new_filament_e_feedrate == 0 ? 100 : new_filament_e_feedrate;

    // set volumetric speed of outer wall ,ignore per obejct,just use default setting
    float outer_wall_volumetric_speed = get_outer_wall_volumetric_speed(m_config, *m_print, new_filament_id, (int)new_fi, get_extruder_id(new_filament_id));
    float         wipe_avoid_pos_x            = 110.f;
    // Logical nozzle grouping (null on paths that don't populate it) + null-safe nozzle ids.
    auto group_result   = m_print->get_layered_nozzle_group_result();
    int  old_nozzle_id  = nozzle_id_for_gcode_placeholder(group_result, old_filament_id, old_extruder_id, m_layer_index);
    int  next_nozzle_id = nozzle_id_for_gcode_placeholder(group_result, (int) new_filament_id, new_extruder_id, m_layer_index);
    DynamicConfig dyn_config;
    dyn_config.set_key_value("outer_wall_volumetric_speed", new ConfigOptionFloat(outer_wall_volumetric_speed));
    dyn_config.set_key_value("previous_extruder", new ConfigOptionInt(old_filament_id));
    dyn_config.set_key_value("next_extruder", new ConfigOptionInt((int)new_filament_id));
    dyn_config.set_key_value("current_hotend", new ConfigOptionInt(
        hotend_id_for_gcode_placeholder(group_result, m_print->is_BBL_printer(), old_filament_id, old_extruder_id, m_layer_index)));
    dyn_config.set_key_value("next_hotend", new ConfigOptionInt(
        hotend_id_for_gcode_placeholder(group_result, m_print->is_BBL_printer(), (int) new_filament_id, new_extruder_id, m_layer_index)));
    dyn_config.set_key_value("current_nozzle_id", new ConfigOptionInt(old_nozzle_id));
    dyn_config.set_key_value("next_nozzle_id", new ConfigOptionInt(next_nozzle_id));
    dyn_config.set_key_value("current_filament_id", new ConfigOptionInt(old_filament_id));
    dyn_config.set_key_value("next_filament_id", new ConfigOptionInt((int)new_filament_id));
    // Orca: nozzle-volume variant of the old/new extruder (see append_tcr). Null-safe: old_extruder_id may be -1.
    {
        const auto &extruder_variants = m_config.printer_extruder_variant.values;
        dyn_config.set_key_value("old_extruder_variant", new ConfigOptionString(
            (old_extruder_id >= 0 && old_extruder_id < (int) extruder_variants.size()) ? extruder_variants[old_extruder_id] : std::string()));
        dyn_config.set_key_value("new_extruder_variant", new ConfigOptionString(
            (new_extruder_id >= 0 && new_extruder_id < (int) extruder_variants.size()) ? extruder_variants[new_extruder_id] : std::string()));
    }
    dyn_config.set_key_value("nozzle_diameter_at_nozzle_id", new ConfigOptionFloats(get_nozzle_diameters_by_nozzle_id(group_result.get())));
    dyn_config.set_key_value("nozzle_volume_types", new ConfigOptionStrings(get_nozzle_volume_types_by_nozzle_id(group_result.get())));
    // Old filament's nozzle-change retract length (filament_retract_length_nc; nil/-1 -> 0).
    dyn_config.set_key_value("filament_retract_length_nc", new ConfigOptionFloat(
        (old_filament_id != -1) ? (float) m_config.filament_retract_length_nc.get_at(get_filament_config_index(old_filament_id)) : 0.f));
    // Current parked-retract length of the incoming filament's extruder.
    dyn_config.set_key_value("new_extruder_retracted_length",
        new ConfigOptionFloat(m_writer.get_extruder_retracted_length((int) new_filament_id)));
    dyn_config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
    dyn_config.set_key_value("layer_z", new ConfigOptionFloat(print_z));
    dyn_config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
    dyn_config.set_key_value("relative_e_axis", new ConfigOptionBool(m_config.use_relative_e_distances));
    dyn_config.set_key_value("toolchange_count", new ConfigOptionInt((int)m_toolchange_count));
    //BBS: fan speed is useless placeholer now, but we don't remove it to avoid
    //slicing error in old change_filament_gcode in old 3MF
    dyn_config.set_key_value("fan_speed", new ConfigOptionInt((int)0));
    dyn_config.set_key_value("old_retract_length", new ConfigOptionFloat(old_retract_length));
    dyn_config.set_key_value("new_retract_length", new ConfigOptionFloat(new_retract_length));
    dyn_config.set_key_value("old_retract_length_toolchange", new ConfigOptionFloat(old_retract_length_toolchange));
    dyn_config.set_key_value("new_retract_length_toolchange", new ConfigOptionFloat(new_retract_length_toolchange));
    dyn_config.set_key_value("old_filament_temp", new ConfigOptionInt(old_filament_temp));
    dyn_config.set_key_value("new_filament_temp", new ConfigOptionInt(new_filament_temp));
    dyn_config.set_key_value("x_after_toolchange", new ConfigOptionFloat(nozzle_pos(0)));
    dyn_config.set_key_value("y_after_toolchange", new ConfigOptionFloat(nozzle_pos(1)));
    dyn_config.set_key_value("z_after_toolchange", new ConfigOptionFloat(nozzle_pos(2)));
    dyn_config.set_key_value("first_flush_volume", new ConfigOptionFloat(wipe_length / 2.f));
    dyn_config.set_key_value("second_flush_volume", new ConfigOptionFloat(wipe_length / 2.f));
    dyn_config.set_key_value("old_filament_e_feedrate", new ConfigOptionInt(old_filament_e_feedrate));
    dyn_config.set_key_value("new_filament_e_feedrate", new ConfigOptionInt(new_filament_e_feedrate));
    dyn_config.set_key_value("travel_point_1_x", new ConfigOptionFloat(float(travel_point_1.x())));
    dyn_config.set_key_value("travel_point_1_y", new ConfigOptionFloat(float(travel_point_1.y())));
    dyn_config.set_key_value("travel_point_2_x", new ConfigOptionFloat(float(travel_point_2.x())));
    dyn_config.set_key_value("travel_point_2_y", new ConfigOptionFloat(float(travel_point_2.y())));
    dyn_config.set_key_value("travel_point_3_x", new ConfigOptionFloat(float(travel_point_3.x())));
    dyn_config.set_key_value("travel_point_3_y", new ConfigOptionFloat(float(travel_point_3.y())));
    dyn_config.set_key_value("wipe_avoid_perimeter", new ConfigOptionBool(false));
    dyn_config.set_key_value("wipe_avoid_pos_x", new ConfigOptionFloat(wipe_avoid_pos_x));
    dyn_config.set_key_value("is_prime_tower_interface", new ConfigOptionBool(false));
    dyn_config.set_key_value("filament_tower_interface_purge_volume", new ConfigOptionFloat(m_config.filament_tower_interface_purge_volume.get_at(new_filament_id)));
    {
        int interface_temp = m_config.filament_tower_interface_print_temp.get_at(new_filament_id);
        if (interface_temp == -1)
            interface_temp = m_config.nozzle_temperature_range_high.get_at(new_fi);
        dyn_config.set_key_value("filament_tower_interface_print_temp", new ConfigOptionInt(interface_temp));
    }
    if (toolchange_temp_override > 0) {
        // Rebuild in filament order: the config arrays may carry per-variant columns, while
        // these placeholder vectors are consumed indexed by filament id.
        size_t num_filaments = m_print->config().filament_type.values.size();
        std::vector<int> temps(num_filaments);
        std::vector<int> first_layer_temps(num_filaments);
        for (size_t i = 0; i < num_filaments; ++i) {
            size_t fi_i = get_filament_config_index((int)i);
            temps[i]             = m_config.nozzle_temperature.get_at(fi_i);
            first_layer_temps[i] = m_config.nozzle_temperature_initial_layer.get_at(fi_i);
        }
        if (new_filament_id < temps.size())
            temps[new_filament_id] = toolchange_temp_override;
        dyn_config.set_key_value("temperature", new ConfigOptionInts(temps));
        dyn_config.set_key_value("nozzle_temperature", new ConfigOptionInts(temps));
        if (new_filament_id < first_layer_temps.size())
            first_layer_temps[new_filament_id] = toolchange_temp_override;
        dyn_config.set_key_value("first_layer_temperature", new ConfigOptionInts(first_layer_temps));
        dyn_config.set_key_value("nozzle_temperature_initial_layer", new ConfigOptionInts(first_layer_temps));
    }

    {
        size_t num_filaments = m_print->config().filament_type.values.size();
        // Fast purge mode uses filament_flush_temp_fast; Default is inert.
        bool   use_fast_flush = m_print->config().prime_volume_mode == PrimeVolumeMode::pvmFast;
        std::vector<double> flush_v_speed(num_filaments);
        std::vector<int>    flush_temps(num_filaments);
        std::vector<double> filament_cooling_before_tower(num_filaments);
        for (size_t idx = 0; idx < num_filaments; ++idx) {
            size_t fi = get_filament_config_index(idx);
            flush_v_speed[idx] = m_print->config().filament_flush_volumetric_speed.get_at(fi);
            if (flush_v_speed[idx] == 0)
                flush_v_speed[idx] = m_print->config().filament_max_volumetric_speed.get_at(fi);
            flush_temps[idx] = use_fast_flush ? m_print->config().filament_flush_temp_fast.get_at(fi)
                                              : m_print->config().filament_flush_temp.get_at(fi);
            if (flush_temps[idx] == 0)
                flush_temps[idx] = m_print->config().nozzle_temperature_range_high.get_at(fi);
            filament_cooling_before_tower[idx] = m_print->config().filament_cooling_before_tower.get_at(fi);
        }
        std::fill(filament_cooling_before_tower.begin(), filament_cooling_before_tower.end(), 0);
        dyn_config.set_key_value("flush_volumetric_speeds", new ConfigOptionFloats(flush_v_speed));
        dyn_config.set_key_value("flush_temperatures", new ConfigOptionInts(flush_temps));
        dyn_config.set_key_value("filament_cooling_before_tower", new ConfigOptionFloats(filament_cooling_before_tower));
    }
    dyn_config.set_key_value("flush_length", new ConfigOptionFloat(wipe_length));

    int flush_count = std::min(g_max_flush_count, (int)std::round(wipe_volume / g_purge_volume_one_time));
    float flush_unit = wipe_length / flush_count;
    int flush_idx = 0;
    for (; flush_idx < flush_count; flush_idx++) {
        char key_value[64] = { 0 };
        snprintf(key_value, sizeof(key_value), "flush_length_%d", flush_idx + 1);
        dyn_config.set_key_value(key_value, new ConfigOptionFloat(flush_unit));
    }

    for (; flush_idx < g_max_flush_count; flush_idx++) {
        char key_value[64] = { 0 };
        snprintf(key_value, sizeof(key_value), "flush_length_%d", flush_idx + 1);
        dyn_config.set_key_value(key_value, new ConfigOptionFloat(0.f));
    }

    // Process the custom change_filament_gcode.
    std::string change_filament_gcode = m_config.change_filament_gcode.value;

    // Move the lift gcode here which is in the change_filament_gcode originally. It follows the Z hop type.
    const LiftType change_lift_type = m_writer.filament() != nullptr ? lift_type_in_place(ZHopType(FILAMENT_CONFIG(z_hop_types))) :
                                                                       LiftType::NormalLift;
    change_filament_gcode = this->retract(false, false, change_lift_type, true) + change_filament_gcode;

    std::string toolchange_gcode_parsed;
    //Orca: Ignore change_filament_gcode if is the first call for a tool change and manual_filament_change is enabled
    if (!change_filament_gcode.empty() && !(m_config.manual_filament_change.value && m_toolchange_count == 1)) {
        dyn_config.set_key_value("toolchange_z", new ConfigOptionFloat(print_z));

        toolchange_gcode_parsed = placeholder_parser_process("change_filament_gcode", change_filament_gcode, new_filament_id, &dyn_config);
        check_add_eol(toolchange_gcode_parsed);
        // toolchange_gcode_parsed is still read below (get_last_z_from_gcode, custom_gcode_changes_tool).
        gcode += wrap_custom_gcode_for_fan_mover(m_config, mark_rack_filament_change(m_config, toolchange_gcode_parsed));

        //BBS
        {
            //BBS: gcode writer doesn't know where the extruder is and whether fan speed is changed after inserting tool change gcode
            //Set this flag so that normal lift will be used the first time after tool change.
            gcode += ";_FORCE_RESUME_FAN_SPEED\n";
            m_writer.set_current_position_clear(false);
            //BBS: check whether custom gcode changes the z position. Update if changed
            double temp_z_after_tool_change;
            if (GCodeProcessor::get_last_z_from_gcode(toolchange_gcode_parsed, temp_z_after_tool_change)) {
                Vec3d pos = m_writer.get_position();
                pos(2) = temp_z_after_tool_change;
                m_writer.set_position(pos);
            }
        }
    }

    // BBS. Reset old extruder E-value.
    // Keep retract length because Custom GCode will guarantee retract length be the same as toolchange
    if (m_config.single_extruder_multi_material) {
        m_writer.reset_e();
    }

    //BBS: don't add T[next extruder] if there is no T cmd on filament change
     //We inform the writer about what is happening, but we may not use the resulting gcode.
    std::string toolchange_command = m_writer.toolchange(new_filament_id, next_nozzle_id);
    if (Extruder *fil = m_writer.filament())
        fil->set_config_index((int)get_filament_config_index((int)fil->id()));
    // See imex_suppresses_bare_toolchange() — only suppress the print-start initial
    // T<n> in parallel modes (the user's imex_mode_gcode + machine_start_gcode owns
    // tool activation there). Mid-print T<n> emits normally; Print::validate blocks
    // multi-color setups where it wouldn't make sense.
    const bool suppress_imex_bare = imex_suppresses_bare_toolchange(m_imex_parallel_mode, m_toolchange_count);
    if (!custom_gcode_changes_tool(toolchange_gcode_parsed, m_writer.toolchange_prefix(), new_filament_id)
        && !suppress_imex_bare)
        gcode += toolchange_command;
    else {
        // user provided his own toolchange gcode, no need to do anything
    }

    // Set the temperature if the wipe tower didn't (not needed for non-single extruder MM)
    if (m_config.single_extruder_multi_material && !m_config.enable_prime_tower) {
        size_t new_fi = get_filament_config_index(new_filament_id);
        int temp = ((m_config.multi_nozzle_diameter_mode.value ? this->filament_in_first_layer_phase((unsigned int) new_filament_id) : m_layer_index <= 0) ? m_config.nozzle_temperature_initial_layer.get_at(new_fi) :
                                         m_config.nozzle_temperature.get_at(new_fi));

        gcode += m_writer.set_temperature(temp, false);
    }

    this->placeholder_parser().set("current_extruder", new_filament_id);
    this->placeholder_parser().set("current_hotend",
        hotend_id_for_gcode_placeholder(group_result, m_print->is_BBL_printer(), (int) new_filament_id, new_extruder_id, m_layer_index));
    // Orca: keep the global current-tool identity coherent for later contexts (see append_tcr).
    this->placeholder_parser().set("current_filament_id", (int) new_filament_id);
    this->placeholder_parser().set("current_extruder_id", new_extruder_id);
    this->placeholder_parser().set("current_nozzle_id", next_nozzle_id);
    {
        size_t fi = get_filament_config_index(new_filament_id);
        this->placeholder_parser().set("retraction_distance_when_cut", m_config.retraction_distances_when_cut.get_at(fi));
        this->placeholder_parser().set("long_retraction_when_cut", m_config.long_retractions_when_cut.get_at(fi));
        this->placeholder_parser().set("retraction_distance_when_ec", m_config.retraction_distances_when_ec.get_at(fi));
        this->placeholder_parser().set("long_retraction_when_ec", m_config.long_retractions_when_ec.get_at(fi));
    }


    // Append the filament start G-code.
    const std::string &filament_start_gcode = m_config.filament_start_gcode.get_at(new_filament_id);
    if (! filament_start_gcode.empty()) {
        // Process the filament_start_gcode for the new filament.
        DynamicConfig config;
        config.set_key_value("layer_num", new ConfigOptionInt(m_layer_index));
        config.set_key_value("layer_z", new ConfigOptionFloat(this->writer().get_position().z() - m_config.z_offset.value));
        config.set_key_value("max_layer_z", new ConfigOptionFloat(m_max_layer_z));
        config.set_key_value("filament_extruder_id", new ConfigOptionInt(int(new_filament_id)));
        if (toolchange_temp_override > 0) {
            // Rebuild in filament order: the config arrays may carry per-variant columns, while
            // these placeholder vectors are consumed indexed by filament id.
            size_t num_filaments = m_print->config().filament_type.values.size();
            std::vector<int> temps(num_filaments);
            std::vector<int> first_layer_temps(num_filaments);
            for (size_t i = 0; i < num_filaments; ++i) {
                size_t fi_i = get_filament_config_index((int)i);
                temps[i]             = m_config.nozzle_temperature.get_at(fi_i);
                first_layer_temps[i] = m_config.nozzle_temperature_initial_layer.get_at(fi_i);
            }
            if (new_filament_id < temps.size())
                temps[new_filament_id] = toolchange_temp_override;
            config.set_key_value("temperature", new ConfigOptionInts(temps));
            config.set_key_value("nozzle_temperature", new ConfigOptionInts(temps));
            if (new_filament_id < first_layer_temps.size())
                first_layer_temps[new_filament_id] = toolchange_temp_override;
            config.set_key_value("first_layer_temperature", new ConfigOptionInts(first_layer_temps));
            config.set_key_value("nozzle_temperature_initial_layer", new ConfigOptionInts(first_layer_temps));
        }
        gcode += this->placeholder_parser_process("filament_start_gcode", filament_start_gcode, new_filament_id, &config);
        if (add_change_filament_624) {
            gcode += "M625\n";
            add_change_filament_624 = false;
        }
        check_add_eol(gcode);
    }
    // Set the new extruder to the operating temperature. With defer_temp_wait the target was
    // already raised before the tool change and the blocking wait belongs to the wipe tower
    // generator, so there is nothing left to restore here.
    if (m_ooze_prevention.enable && !defer_temp_wait)
        gcode += m_ooze_prevention.post_toolchange(*this);

    // See the note on the single-extruder path above: -1 outside IMEX parallel modes.
    gcode += set_filament_pressure_advance(new_filament_id,
        imex_pem_tool_for((int) new_filament_id, m_imex_parallel_mode, m_config.physical_extruder_map));
    //Orca: tool changer or IDEX's firmware may change Z position, so we set it to unknown/undefined
    m_last_pos_defined = false;
    if (position_before_toolchange)
        this->synchronize_toolchange_position(*position_before_toolchange, gcode);

    return gcode;
}

std::string GCode::set_filament_pressure_advance(unsigned int filament_id, int tool)
{
    const size_t fi = get_filament_config_index(filament_id);
    if (!m_config.enable_pressure_advance.get_at(fi))
        return {};
    // Orca: Adaptive PA
    // Reset Adaptive PA processor last PA value
    m_pa_processor->resetPreviousPA(m_config.pressure_advance.get_at(fi));
    // tool >= 0 addresses one IMEX carriage explicitly; -1 omits the qualifier, so every
    // caller that does not pass one emits exactly what it did before.
    return m_writer.set_pressure_advance(m_config.pressure_advance.get_at(fi), tool);
}

inline std::string polygon_to_string(const Polygon &polygon, Print *print, bool is_print_space = false) {
    std::ostringstream gcode;
    gcode << "[";
    for (const Point &p : polygon.points) {
        const auto v = is_print_space ? Vec2d(p.x(), p.y()) : print->translate_to_print_space(p);
        gcode << "[" << v.x() << "," << v.y() << "],";
    }
    const auto first_v = is_print_space ? Vec2d(polygon.points.front().x(), polygon.points.front().y())
                                        : print->translate_to_print_space(polygon.points.front());
    gcode << "[" << first_v.x() << "," << first_v.y() << "]";
    gcode << "]";
    return gcode.str();
}
// Numbers the objects, and their instances both within each object (id) and across the print
// (unique_id). The "; printing object" comments and the exclude-object commands label objects with these ids.
void GCode::assign_object_label_ids(Print &print)
{
    m_instance_names.clear();
    size_t object_id = 0;
    size_t unique_id = 0;
    for (PrintObject *object : print.objects()) {
        object->set_id(object_id++);
        size_t inst_id = 0;
        for (PrintInstance &inst : object->instances()) {
            inst.id        = inst_id++;
            inst.unique_id = unique_id++;
        }
    }
}

// Writes the exclude-object definitions for the ids assign_object_label_ids() set.
std::string GCode::set_object_info(Print *print) {
    const auto gflavor = print->config().gcode_flavor.value;
    if (print->is_BBL_printer() ||
        (gflavor != gcfKlipper && !labels_objects_with_m486(gflavor)))
        return "";
    // PA_Line draws its own pattern instead of the objects, so they never start or stop and a
    // definition would name an object the printer never sees.
    if (print->calib_mode() == CalibMode::Calib_PA_Line)
        return "";
    // PA_Pattern draws its pattern outside the objects, and Klipper's adaptive bed mesh and purge
    // macros read the outlines to find the print, so every outline covers the pattern's area.
    const bool is_pa_pattern = print->calib_mode() == CalibMode::Calib_PA_Pattern;
    Polygon    pattern_area;
    if (is_pa_pattern) {
        BoundingBoxf bbox_bed(print->config().printable_area.values);
        bbox_bed.offset(-25.0);
        pattern_area.append(Point(bbox_bed.min.x(), bbox_bed.min.y()));
        pattern_area.append(Point(bbox_bed.max.x(), bbox_bed.min.y()));
        pattern_area.append(Point(bbox_bed.max.x(), bbox_bed.max.y()));
        pattern_area.append(Point(bbox_bed.min.x(), bbox_bed.max.y()));
    }
    std::ostringstream gcode;
    for (PrintObject* object : print->objects()) {
        for (PrintInstance& inst : object->instances()) {
            // Outlines are in plate coordinates. On a belt printer that is the frame after
            // the slicing rotation has been undone and before the G-code axis remap and
            // machine-frame shear: where the object stands on the belt, which is what an
            // object picker shows. Klipper cancels by name, so nothing depends on more.
            auto bbox      = inst.get_bounding_box();
            auto center    = print->translate_to_print_space(Vec2d(bbox.center().x(), bbox.center().y()));
            const std::string &inst_name = instance_name(inst);
            if (gflavor == gcfKlipper) {
                gcode << "EXCLUDE_OBJECT_DEFINE NAME=" << inst_name << " CENTER=" << center.x() << "," << center.y()
                      << " POLYGON="
                      << (is_pa_pattern ? polygon_to_string(pattern_area, print, true) :
                                          polygon_to_string(inst.get_convex_hull_2d(), print))
                      << "\n";
            } else if (labels_objects_with_m486(gflavor)) {
                gcode << "M486 S" << std::to_string(inst.unique_id);
                if (gflavor == gcfRepRapFirmware)
                    gcode << " A"
                          << "\"" << inst_name << "\"";
                else
                    gcode << "\nM486 A" << inst_name;
                gcode << "\nM486 S-1\n";
            }
        }
    }

    return gcode.str();
}

// Whether an object layer lies entirely past the first-layer band above the belt:
// 1 when its lowest point is at least one band thickness above the belt, 0 when
// any of it is inside the band, -1 when the belt surface is not known for this
// layer (not a belt print, or no object layer), in which case the caller falls
// back to the slicing layer index.
int GCode::belt_layer_past_first_layer_band(const Layer *object_layer) const
{
    if (object_layer == nullptr)
        return -1;
    // The belt surface is linear in the sliced XY, so a bbox's lowest point above
    // it is at one of its corners.
    double min_height = std::numeric_limits<double>::max();
    bool   known      = false;
    for (const BoundingBox &bb : object_layer->lslices_bboxes) {
        const double xs[2] = { unscale<double>(bb.min.x()), unscale<double>(bb.max.x()) };
        const double ys[2] = { unscale<double>(bb.min.y()), unscale<double>(bb.max.y()) };
        for (double x : xs)
            for (double y : ys) {
                double h;
                if (! this->belt_height_above_floor(Vec3d(x, y, object_layer->print_z), h))
                    return -1;
                known      = true;
                min_height = std::min(min_height, h);
            }
    }
    if (! known)
        return -1;
    return min_height >= this->first_layer_band_mm() - EPSILON ? 1 : 0;
}

bool GCode::belt_path_height(const ExtrusionPath &path, const Point3 &p, double &height_mm) const
{
    // A belt brim apron band has no Layer of its own, so it publishes its Z through
    // m_belt_brim_z; without that the belt would be probed at Z=0 and the apron
    // misjudged for fan and speed.
    const double z = m_layer ? m_layer->print_z : (m_belt_brim_z ? *m_belt_brim_z : 0.0);
    const Vec3d  point(unscale<double>(p.x()), unscale<double>(p.y()), path.z_contoured ? z + unscale<double>(p.z()) : z);
    if (! this->belt_height_above_floor(point, height_mm, path.width))
        return false;
    // The brim's lines are as wide as the bands are far apart, not as the bead they lay.
    if (path.role() == erBrim)
        height_mm = 0.;
    return true;
}

bool GCode::belt_height_above_floor(const Vec3d &point_slicing_mm, double &height_mm, double width) const
{
    // The owning object, which is what carries the belt description.  During
    // object-brim and coincident-apron emission m_layer still points at whichever
    // object was visited last (or at nothing at all), so those paths publish the
    // owner explicitly -- otherwise a brim's speed would depend on plate order.
    const PrintObject *object = m_belt_floor_object != nullptr ? m_belt_floor_object
                              : (m_layer != nullptr ? m_layer->object() : nullptr);
    if (object == nullptr)
        return false;
    const SlicingParameters &sp = object->slicing_parameters();
    // Deliberately NOT BeltFloorContext: its init() folds in
    // belt_support_floor_offset, a support-generator diagnostic. Letting that
    // option move the model's first-layer speed band would be a surprising
    // coupling -- a negative value would switch the slowdown off entirely.
    // The belt surface itself is just shear * u + z_shift.
    if (std::abs(sp.belt_floor_shear_factor) < EPSILON)
        return false;
    const double u = sp.belt_floor_from_axis == 0 ? point_slicing_mm.x() : point_slicing_mm.y();
    const double floor_z = sp.belt_floor_shear_factor * u + sp.belt_floor_z_shift;
    // Measured along the slicing Z, not perpendicular to the belt: layers are
    // horizontal slabs in the sliced frame, so the slab holding the material that
    // rests on the belt at this point is the one within one layer height of it.
    // A perpendicular measure would shrink the band by 1/cos(tilt).
    height_mm = point_slicing_mm.z() - floor_z - 0.5 * width * std::abs(sp.belt_floor_shear_factor);
    return true;
}

// convert a model-space scaled point into G-code coordinates
Vec2d GCode::point_to_gcode(const Point &point) const
{
    Vec2d extruder_offset = EXTRUDER_CONFIG(extruder_offset);
    return unscale(point) + m_origin - extruder_offset;
}

Vec3d GCode::point_to_gcode(const Point3& point) const
{
    Vec2d extruder_offset = EXTRUDER_CONFIG(extruder_offset);
    Vec2d xy              = unscale(point.to_point()) + m_origin - extruder_offset;
    return Vec3d(xy.x(), xy.y(), unscale_(point.z()));
}

// convert a model-space scaled point into G-code coordinates
Point GCode::gcode_to_point(const Vec2d &point) const
{
    Vec2d pt = point - m_origin;
    if (const Extruder *extruder = m_writer.filament(); extruder)
        // This function may be called at the very start from toolchange G-code when the extruder is not assigned yet.
        pt += m_config.extruder_offset.get_at(extruder->extruder_id());
    return scaled<coord_t>(pt);
        
}

Vec2d GCode::point_to_gcode_quantized(const Point& point) const
{
    Vec2d p = this->point_to_gcode(point);
    const bool high_precision = m_writer.high_precision();
    return { GCodeFormatter::quantize_xyz(p.x(), high_precision), GCodeFormatter::quantize_xyz(p.y(), high_precision) };
}

Vec3d GCode::point_to_gcode_quantized(const Point3& point) const
{
    Vec3d p = this->point_to_gcode(point);
    const bool high_precision = m_writer.high_precision();
    return { GCodeFormatter::quantize_xyz(p.x(), high_precision), GCodeFormatter::quantize_xyz(p.y(), high_precision),
             GCodeFormatter::quantize_xyz(p.z(), high_precision) };
}

// Goes through by_region std::vector and returns reference to a subvector of entities, that are to be printed
// during infill/perimeter wiping, or normally (depends on wiping_entities parameter)
// Fills in by_region_per_copy_cache and returns its reference.
const std::vector<GCode::ObjectByExtruder::Island::Region>& GCode::ObjectByExtruder::Island::by_region_per_copy(std::vector<Region> &by_region_per_copy_cache, unsigned int copy, unsigned int extruder, bool wiping_entities) const
{
    bool has_overrides = false;
    for (const auto& reg : by_region)
        if (! reg.infills_overrides.empty() || ! reg.perimeters_overrides.empty()) {
            has_overrides = true;
            break;
        }

    // Data is cleared, but the memory is not.
    by_region_per_copy_cache.clear();

    if (! has_overrides)
        // Simple case. No need to copy the regions.
        return wiping_entities ? by_region_per_copy_cache : this->by_region;

    // Complex case. Some of the extrusions of some object instances are to be printed first - those are the wiping extrusions.
    // Some of the extrusions of some object instances are printed later - those are the clean print extrusions.
    // Filter out the extrusions based on the infill_overrides / perimeter_overrides:

    for (const auto& reg : by_region) {
        by_region_per_copy_cache.emplace_back(); // creates a region in the newly created Island

        // Now we are going to iterate through perimeters and infills and pick ones that are supposed to be printed
        // References are used so that we don't have to repeat the same code
        for (int iter = 0; iter < 2; ++iter) {
            const std::vector<const ExtrusionEntity*>&						entities    = (iter ? reg.infills : reg.perimeters);
            std::vector<const ExtrusionEntity*>&							target_eec  = (iter ? by_region_per_copy_cache.back().infills : by_region_per_copy_cache.back().perimeters);
            const std::vector<const WipingExtrusions::ExtruderPerCopy*>& 	overrides   = (iter ? reg.infills_overrides : reg.perimeters_overrides);

            // Now the most important thing - which extrusion should we print.
            // See function ToolOrdering::get_extruder_overrides for details about the negative numbers hack.
            if (wiping_entities) {
                // Apply overrides for this region.
                for (unsigned int i = 0; i < overrides.size(); ++ i) {
                    const WipingExtrusions::ExtruderPerCopy *this_override = overrides[i];
                    // This copy (aka object instance) should be printed with this extruder, which overrides the default one.
                    if (this_override != nullptr && (*this_override)[copy] == int(extruder))
                        target_eec.emplace_back(entities[i]);
                }
            } else {
                // Apply normal extrusions (non-overrides) for this region.
                unsigned int i = 0;
                for (; i < overrides.size(); ++ i) {
                    const WipingExtrusions::ExtruderPerCopy *this_override = overrides[i];
                    // This copy (aka object instance) should be printed with this extruder, which shall be equal to the default one.
                    if (this_override == nullptr || (*this_override)[copy] == -int(extruder)-1)
                        target_eec.emplace_back(entities[i]);
                }
                for (; i < entities.size(); ++ i)
                    target_eec.emplace_back(entities[i]);
            }
        }
    }
    return by_region_per_copy_cache;
}

// This function takes the eec and appends its entities to either perimeters or infills of this Region (depending on the first parameter)
// It also saves pointer to ExtruderPerCopy struct (for each entity), that holds information about which extruders should be used for which copy.
void GCode::ObjectByExtruder::Island::Region::append(const Type type, const ExtrusionEntityCollection* eec, const WipingExtrusions::ExtruderPerCopy* copies_extruder)
{
    // We are going to manipulate either perimeters or infills, exactly in the same way. Let's create pointers to the proper structure to not repeat ourselves:
    std::vector<const ExtrusionEntity*>*					perimeters_or_infills;
    std::vector<const WipingExtrusions::ExtruderPerCopy*>* 	perimeters_or_infills_overrides;

    switch (type) {
    case PERIMETERS:
        perimeters_or_infills 			= &perimeters;
        perimeters_or_infills_overrides = &perimeters_overrides;
        break;
    case INFILL:
        perimeters_or_infills 			= &infills;
        perimeters_or_infills_overrides = &infills_overrides;
        break;
    default:
    	throw Slic3r::InvalidArgument("Unknown parameter!");
    }

    // First we append the entities, there are eec->entities.size() of them:
    size_t old_size = perimeters_or_infills->size();
    size_t new_size = old_size + (eec->can_sort() ? eec->entities.size() : 1);
    perimeters_or_infills->reserve(new_size);
    if (eec->can_sort()) {
        for (auto* ee : eec->entities)
            perimeters_or_infills->emplace_back(ee);
    } else
        perimeters_or_infills->emplace_back(eec);

    if (copies_extruder != nullptr) {
        // Don't reallocate overrides if not needed.
        // Missing overrides are implicitely considered non-overridden.
        perimeters_or_infills_overrides->reserve(new_size);
        perimeters_or_infills_overrides->resize(old_size, nullptr);
        perimeters_or_infills_overrides->resize(new_size, copies_extruder);
    }
}

// Index into std::vector<LayerToPrint>, which contains Object and Support layers for the current print_z, collected for
// a single object, or for possibly multiple objects with multiple instances.


} // namespace Slic3r
