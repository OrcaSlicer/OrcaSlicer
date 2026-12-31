// Tree supports by Thomas Rahm, losely based on Tree Supports by CuraEngine.
// Original source of Thomas Rahm's tree supports:
// https://github.com/ThomasRahm/CuraEngine
//
// Original CuraEngine copyright:
// Copyright (c) 2021 Ultimaker B.V.
// CuraEngine is released under the terms of the AGPLv3 or higher.

#include "TreeSupport3D.hpp"
#include "AABBTreeIndirect.hpp"
#include "AABBTreeLines.hpp"
#include "BuildVolume.hpp"
#include "ClipperUtils.hpp"
#include "EdgeGrid.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "Fill/Fill.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Fill/FillBase.hpp"
#include "Layer.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Line.hpp"
#include "Print.hpp"
#include "MultiPoint.hpp"
#include "Polygon.hpp"
#include "Polyline.hpp"
#include "MutablePolygon.hpp"
#include "BeltFloorContext.hpp"
#include "libslic3r/Support/TreeSupportCommon.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Support/TreeModelVolumes.hpp"
#include "libslic3r/Support/SupportParameters.hpp"
#include "libslic3r/Support/SupportLayer.hpp"
#include "OrganicToolpaths.hpp"
#include "SupportCommon.hpp"
#include "libslic3r/Surface.hpp"
#include "TriangleMesh.hpp"
#include "TriangleMeshSlicer.hpp"
#include "TreeSupport.hpp"
#include "I18N.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Utils.hpp"

#include <algorithm>
#include <array>
#include <Eigen/Geometry>
#include <atomic>
#include <cassert>
#include <chrono>
#include <cstdint>
#include <functional>
#include <initializer_list>
#include <cstdlib>
#include <cmath>
#include <map>
#include <limits>
#include <memory>
#include <math.h>
#include <numeric>
#include <iterator>
#include <mutex>
#include <optional>
#include <stdio.h>
#include <string>
#include <string_view>

#include <boost/log/trivial.hpp>

#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <tbb/parallel_for_each.h>
#include <tbb/parallel_invoke.h>
#include <tbb/partitioner.h>
#include <tbb/spin_mutex.h>
#include <tbb/task_arena.h>
#include <vector>
#include <utility>
#include <unordered_map>
#include <unordered_set>
#include <tuple>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/MultiMaterialSegmentation.hpp"
#include "libslic3r/Slicing.hpp"

#if defined(TREE_SUPPORT_SHOW_ERRORS) && defined(_WIN32)
    #define TREE_SUPPORT_SHOW_ERRORS_WIN32
#endif

#define TREE_SUPPORT_ORGANIC_NUDGE_NEW 1

#ifndef TREE_SUPPORT_ORGANIC_NUDGE_NEW
// Old version using OpenVDB, works but it is extremely slow for complex meshes.
#include "../OpenVDBUtilsLegacy.hpp"
#include <openvdb/tools/VolumeToSpheres.h>
#endif // TREE_SUPPORT_ORGANIC_NUDGE_NEW

#ifndef _L
#define _L(s) Slic3r::I18N::translate(s)
#endif


namespace Slic3r
{

namespace TreeSupport3D
{

using LineInformation = std::vector<std::pair<Point, LineStatus>>;
using LineInformations = std::vector<LineInformation>;
using namespace std::literals;

static inline void validate_range(const Point &pt)
{
    static constexpr const int32_t hi = 65536 * 16384;
    if (pt.x() > hi || pt.y() > hi || -pt.x() > hi || -pt.y() > hi)
      throw RuntimeError("Coordinate outside allowed range");
}

static inline void validate_range(const Points &points)
{
    for (const Point &p : points)
        validate_range(p);
}

static inline void validate_range(const MultiPoint &mp)
{
    validate_range(mp.points);
}

static inline void validate_range(const Polygons &polygons)
{
    for (const Polygon &p : polygons)
        validate_range(p);
}

static inline void validate_range(const Polylines &polylines)
{
    for (const Polyline &p : polylines)
        validate_range(p);
}

static inline void validate_range(const LineInformation &lines)
{
    for (const auto& p : lines)
        validate_range(p.first);
}

static inline void validate_range(const LineInformations &lines)
{
    for (const LineInformation &l : lines)
        validate_range(l);
}

static inline void check_self_intersections(const Polygons &polygons, const std::string_view message)
{
#ifdef TREE_SUPPORT_SHOW_ERRORS_WIN32
    if (!intersecting_edges(polygons).empty())
        ::MessageBoxA(nullptr, (std::string("TreeSupport infill self intersections: ") + std::string(message)).c_str(), "Bug detected!", MB_OK | MB_SYSTEMMODAL | MB_SETFOREGROUND | MB_ICONWARNING);
#endif // TREE_SUPPORT_SHOW_ERRORS_WIN32
}
static inline void check_self_intersections(const ExPolygon &expoly, const std::string_view message)
{
#ifdef TREE_SUPPORT_SHOW_ERRORS_WIN32
    check_self_intersections(to_polygons(expoly), message);
#endif // TREE_SUPPORT_SHOW_ERRORS_WIN32
}

static std::vector<std::pair<TreeSupportSettings, std::vector<size_t>>> group_meshes(const Print &print, const std::vector<size_t> &print_object_ids)
{
    std::vector<std::pair<TreeSupportSettings, std::vector<size_t>>> grouped_meshes;

    size_t largest_printed_mesh_idx = 0;

    // Group all meshes that can be processed together. NOTE this is different from mesh-groups! Only one setting object is needed per group,
    // as different settings in the same group may only occur in the tip, which uses the original settings objects from the meshes.
    for (size_t object_id : print_object_ids) {
        const PrintObject       &print_object  = *print.get_object(object_id);

        bool found_existing_group = false;
        TreeSupportSettings next_settings{ TreeSupportMeshGroupSettings{ print_object }, print_object.slicing_parameters() };
        //FIXME for now only a single object per group is enabled.
#if 0
        for (size_t idx = 0; idx < grouped_meshes.size(); ++ idx)
            if (next_settings == grouped_meshes[idx].first) {
                found_existing_group = true;
                grouped_meshes[idx].second.emplace_back(object_id);
                // handle some settings that are only used for performance reasons. This ensures that a horrible set setting intended to improve performance can not reduce it drastically.
                grouped_meshes[idx].first.performance_interface_skip_layers = std::min(grouped_meshes[idx].first.performance_interface_skip_layers, next_settings.performance_interface_skip_layers);
            }
#endif
        if (! found_existing_group)
            grouped_meshes.emplace_back(next_settings, std::vector<size_t>{ object_id });

        // no need to do this per mesh group as adaptive layers and raft setting are not setable per mesh.
        if (print.get_object(largest_printed_mesh_idx)->layers().back()->print_z < print_object.layers().back()->print_z)
            largest_printed_mesh_idx = object_id;
    }

#if 0
    {
        std::vector<coord_t> known_z(storage.meshes[largest_printed_mesh_idx].layers.size());
        for (size_t z = 0; z < storage.meshes[largest_printed_mesh_idx].layers.size(); z++)
            known_z[z] = storage.meshes[largest_printed_mesh_idx].layers[z].printZ;
        for (size_t idx = 0; idx < grouped_meshes.size(); ++ idx)
            grouped_meshes[idx].first.setActualZ(known_z);
    }
#endif

    return grouped_meshes;
}

#if 0
// todo remove as only for debugging relevant
[[nodiscard]] static std::string getPolygonAsString(const Polygons& poly)
{
    std::string ret;
    for (auto path : poly)
        for (Point p : path) {
            if (ret != "")
                ret += ",";
            ret += "(" + std::to_string(p.x()) + "," + std::to_string(p.y()) + ")";
        }
    return ret;
}

[[nodiscard]] static const std::vector<Polygons> generate_overhangs(const TreeSupportSettings &settings, PrintObject &print_object, std::function<void()> throw_on_cancel)
{
    const size_t num_raft_layers   = settings.raft_layers.size();
    const size_t num_object_layers = print_object.layer_count();
    const size_t num_layers        = num_object_layers + num_raft_layers;
    std::vector<Polygons> out(num_layers, Polygons{});

    const PrintConfig       &print_config           = print_object.print()->config();
    const PrintObjectConfig &config                 = print_object.config();
    const bool               support_auto           = config.enable_support.value && is_auto(config.support_type.value);
    const int                support_enforce_layers = config.enforce_support_layers.value;
    std::vector<Polygons>    enforcers_layers{ print_object.slice_support_enforcers() };
    std::vector<Polygons>    blockers_layers{ print_object.slice_support_blockers() };
    print_object.project_and_append_custom_facets(false, EnforcerBlockerType::ENFORCER, enforcers_layers);
    print_object.project_and_append_custom_facets(false, EnforcerBlockerType::BLOCKER, blockers_layers);
    const int                support_threshold      = config.support_threshold_angle.value;
    const bool               support_threshold_auto = support_threshold == 0;
    // +1 makes the threshold inclusive
    double                   tan_threshold          = support_threshold_auto ? 0. : tan(M_PI * double(support_threshold + 1) / 180.);
    // Build plate tilt: compute per-layer XY shift for tilted gravity direction
    const Vec2d              tilt_slope             = build_plate_tilt_slope(print_config);
    const bool               has_tilt               = tilt_slope.cwiseAbs().maxCoeff() > EPSILON;
    //FIXME this is a fudge constant!
    auto                     enforcer_overhang_offset = scaled<double>(config.tree_support_tip_diameter.value);
    const coordf_t radius_sample_resolution = g_config_tree_support_collision_resolution;

    // calc the extrudable expolygons of each layer
    const coordf_t extrusion_width = config.line_width.value;
    const coordf_t extrusion_width_scaled = scale_(extrusion_width);
    tbb::parallel_for(tbb::blocked_range<size_t>(0, print_object.layer_count()),
        [&](const tbb::blocked_range<size_t>& range) {
            for (size_t layer_nr = range.begin(); layer_nr < range.end(); layer_nr++) {
                if (print_object.print()->canceled())
                    break;
                Layer* layer = print_object.get_layer(layer_nr);
                // Filter out areas whose diameter that is smaller than extrusion_width, but we don't want to lose any details.
                layer->lslices_extrudable = intersection_ex(layer->lslices, offset2_ex(layer->lslices, -extrusion_width_scaled / 2, extrusion_width_scaled));
            }
        });

    size_t num_overhang_layers = support_auto ? num_object_layers : std::min(num_object_layers, std::max(size_t(support_enforce_layers), enforcers_layers.size()));
    tbb::parallel_for(tbb::blocked_range<LayerIndex>(1, num_overhang_layers),
        [&print_object, &config, &print_config, &enforcers_layers, &blockers_layers,
         support_auto, support_enforce_layers, support_threshold_auto, tan_threshold, enforcer_overhang_offset, num_raft_layers, radius_sample_resolution, has_tilt, tilt_slope, &throw_on_cancel, &out]
        (const tbb::blocked_range<LayerIndex> &range) {
        for (LayerIndex layer_id = range.begin(); layer_id < range.end(); ++ layer_id) {
            const Layer   &current_layer  = *print_object.get_layer(layer_id);
            const Layer   &lower_layer    = *print_object.get_layer(layer_id - 1);
            // Full overhangs with zero lower_layer_offset and no blockers applied.
            Polygons       raw_overhangs;
            bool           raw_overhangs_calculated = false;
            // Final overhangs.
            Polygons       overhangs;
            // For how many layers full overhangs shall be supported.
            const bool     enforced_layer = layer_id < support_enforce_layers;
            if (support_auto || enforced_layer) {
                float lower_layer_offset;
                if (enforced_layer)
                    lower_layer_offset = 0;
                else if (support_threshold_auto) {
                    float external_perimeter_width = 0;
                    for (const LayerRegion *layerm : lower_layer.regions())
                        external_perimeter_width += layerm->flow(frExternalPerimeter).scaled_width();
                    external_perimeter_width /= lower_layer.region_count();
                    lower_layer_offset = external_perimeter_width - float(scale_(config.support_threshold_overlap.get_abs_value(unscale_(external_perimeter_width))));
                } else
                    lower_layer_offset = scaled<float>(lower_layer.height / tan_threshold);
                // Apply build plate tilt: shift lower layer polygons to simulate tilted gravity
                Polygons lower_layer_offseted;
                if (has_tilt) {
                    Polygons lower_src = to_polygons(lower_layer.lslices_extrudable);
                    translate(lower_src, Point::new_scale(tilt_slope * lower_layer.height));
                    lower_layer_offseted = offset(lower_src, lower_layer_offset);
                } else {
                    lower_layer_offseted = offset(lower_layer.lslices_extrudable, lower_layer_offset);
                }
                overhangs = diff(current_layer.lslices_extrudable, lower_layer_offseted);
                if (lower_layer_offset == 0) {
                    raw_overhangs = overhangs;
                    raw_overhangs_calculated = true;
                }
                if (! (enforced_layer || blockers_layers.empty() || blockers_layers[layer_id].empty()))
                    overhangs = diff(overhangs, offset_ex(union_(blockers_layers[layer_id]), scale_(radius_sample_resolution)), ApplySafetyOffset::Yes);
                //if (config.bridge_no_support) {
                //    for (const LayerRegion *layerm : current_layer.regions())
                //        remove_bridges_from_contacts(print_config, lower_layer, *layerm,
                //            float(layerm->flow(frExternalPerimeter).scaled_width()), overhangs);
                //}
            }
            //check_self_intersections(overhangs, "generate_overhangs1");
            if (! enforcers_layers.empty() && ! enforcers_layers[layer_id].empty()) {
                // Has some support enforcers at this layer, apply them to the overhangs, don't apply the support threshold angle.
                //enforcers_layers[layer_id] = union_(enforcers_layers[layer_id]);
                //check_self_intersections(enforcers_layers[layer_id], "generate_overhangs - enforcers");
                //check_self_intersections(to_polygons(lower_layer.lslices), "generate_overhangs - lowerlayers");
                if (Polygons enforced_overhangs = intersection(raw_overhangs_calculated ? raw_overhangs : diff(current_layer.lslices, lower_layer.lslices), enforcers_layers[layer_id] /*, ApplySafetyOffset::Yes */);
                    ! enforced_overhangs.empty()) {
                    //FIXME this is a hack to make enforcers work on steep overhangs.
                    //check_self_intersections(enforced_overhangs, "generate_overhangs - enforced overhangs1");
                    //Polygons enforced_overhangs_prev = enforced_overhangs;
                    //check_self_intersections(to_polygons(union_ex(enforced_overhangs)), "generate_overhangs - enforced overhangs11");
                    //check_self_intersections(offset(union_ex(enforced_overhangs),
                    //FIXME enforcer_overhang_offset is a fudge constant!
                    enforced_overhangs = diff(offset(union_ex(enforced_overhangs), enforcer_overhang_offset),
                        lower_layer.lslices);
                    //check_self_intersections(enforced_overhangs, "generate_overhangs - enforced overhangs2");
                    overhangs = overhangs.empty() ? std::move(enforced_overhangs) : union_(overhangs, enforced_overhangs);
                    //check_self_intersections(overhangs, "generate_overhangs - enforcers");
                }
            }
            out[layer_id + num_raft_layers] = std::move(overhangs);
            throw_on_cancel();
        }
    });

#if 0
    if (num_raft_layers > 0) {
        const Layer   &first_layer = *print_object.get_layer(0);
        // Final overhangs.
        Polygons       overhangs = 
            // Don't apply blockes on raft layer.
            //(! blockers_layers.empty() && ! blockers_layers[layer_id].empty() ? 
            //    diff(first_layer.lslices, blockers_layers[layer_id], ApplySafetyOffset::Yes) :
                to_polygons(first_layer.lslices);
#if 0
        if (! enforcers_layers.empty() && ! enforcers_layers[layer_id].empty()) {
            if (Polygons enforced_overhangs = intersection(first_layer.lslices, enforcers_layers[layer_id] /*, ApplySafetyOffset::Yes */);
                ! enforced_overhangs.empty()) {
                //FIXME this is a hack to make enforcers work on steep overhangs.
                //FIXME enforcer_overhang_offset is a fudge constant!
                enforced_overhangs = offset(union_ex(enforced_overhangs), enforcer_overhang_offset);
                overhangs = overhangs.empty() ? std::move(enforced_overhangs) : union_(overhangs, enforced_overhangs);
            }
        }   
#endif
        out[num_raft_layers] = std::move(overhangs);
        throw_on_cancel();
    }
#endif

    return out;
}
#endif

/*!
 * \brief Precalculates all avoidances, that could be required.
 *
 * \param storage[in] Background storage to access meshes.
 * \param currently_processing_meshes[in] Indexes of all meshes that are processed in this iteration
 */
[[nodiscard]] static LayerIndex precalculate(const Print &print, const std::vector<Polygons> &overhangs, const TreeSupportSettings &config, const std::vector<size_t> &object_ids, TreeModelVolumes &volumes, std::function<void()> throw_on_cancel)
{
    // calculate top most layer that is relevant for support
    LayerIndex max_layer = 0;
    for (size_t object_id : object_ids) {
        const PrintObject &print_object      = *print.get_object(object_id);
        const int       num_raft_layers      = int(config.raft_layers.size());
        const int       num_layers           = int(print_object.layer_count()) + num_raft_layers;
        int             max_support_layer_id = 0;
        for (int layer_id = std::max<int>(num_raft_layers, 1); layer_id < num_layers; ++ layer_id)
            if (! overhangs[layer_id].empty())
                max_support_layer_id = layer_id;
        max_layer = std::max(max_support_layer_id - int(config.z_distance_top_layers), 0);
    }
    if (max_layer > 0)
        // The actual precalculation happens in TreeModelVolumes.
        volumes.precalculate(*print.get_object(object_ids.front()), max_layer, throw_on_cancel);
    return max_layer;
}

// picked from convert_lines_to_internal()
[[nodiscard]] LineStatus get_avoidance_status(const Point& p, coord_t radius, LayerIndex layer_idx,
    const TreeModelVolumes& volumes, const TreeSupportSettings& config)
{
    const bool min_xy_dist = config.xy_distance > config.xy_min_distance;

    LineStatus type = LineStatus::INVALID;

    if (!contains(volumes.getAvoidance(radius, layer_idx, TreeModelVolumes::AvoidanceType::FastSafe, false, min_xy_dist), p))
        type = LineStatus::TO_BP_SAFE;
    else if (!contains(volumes.getAvoidance(radius, layer_idx, TreeModelVolumes::AvoidanceType::Fast, false, min_xy_dist), p))
        type = LineStatus::TO_BP;
    else if (config.support_rests_on_model && !contains(volumes.getAvoidance(radius, layer_idx, TreeModelVolumes::AvoidanceType::FastSafe, true, min_xy_dist), p))
        type = LineStatus::TO_MODEL_GRACIOUS_SAFE;
    else if (config.support_rests_on_model && !contains(volumes.getAvoidance(radius, layer_idx, TreeModelVolumes::AvoidanceType::Fast, true, min_xy_dist), p))
        type = LineStatus::TO_MODEL_GRACIOUS;
    else if (config.support_rests_on_model && !contains(volumes.getCollision(radius, layer_idx, min_xy_dist), p))
        type = LineStatus::TO_MODEL;

    return type;
}

/*!
 * \brief Converts a Polygons object representing a line into the internal format.
 *
 * \param polylines[in] The Polyline that will be converted.
 * \param layer_idx[in] The current layer.
 * \return All lines of the \p polylines object, with information for each point regarding in which avoidance it is currently valid in.
 */
// Called by generate_initial_areas()
[[nodiscard]] static LineInformations convert_lines_to_internal(
    const TreeModelVolumes &volumes, const TreeSupportSettings &config,
    const Polylines &polylines, LayerIndex layer_idx)
{
    const bool min_xy_dist = config.xy_distance > config.xy_min_distance;

    LineInformations result;
    // Also checks if the position is valid, if it is NOT, it deletes that point
    for (const Polyline &line : polylines) {
        LineInformation res_line;
        for (Point p : line) {
            if (! contains(volumes.getAvoidance(config.getRadius(0), layer_idx, TreeModelVolumes::AvoidanceType::FastSafe, false, min_xy_dist), p))
                res_line.emplace_back(p, LineStatus::TO_BP_SAFE);
            else if (! contains(volumes.getAvoidance(config.getRadius(0), layer_idx, TreeModelVolumes::AvoidanceType::Fast, false, min_xy_dist), p))
                res_line.emplace_back(p, LineStatus::TO_BP);
            else if (config.support_rests_on_model && ! contains(volumes.getAvoidance(config.getRadius(0), layer_idx, TreeModelVolumes::AvoidanceType::FastSafe, true, min_xy_dist), p))
                res_line.emplace_back(p, LineStatus::TO_MODEL_GRACIOUS_SAFE);
            else if (config.support_rests_on_model && ! contains(volumes.getAvoidance(config.getRadius(0), layer_idx, TreeModelVolumes::AvoidanceType::Fast, true, min_xy_dist), p))
                res_line.emplace_back(p, LineStatus::TO_MODEL_GRACIOUS);
            else if (config.support_rests_on_model && ! contains(volumes.getCollision(config.getRadius(0), layer_idx, min_xy_dist), p))
                res_line.emplace_back(p, LineStatus::TO_MODEL);
            else if (!res_line.empty()) {
                result.emplace_back(res_line);
                res_line.clear();
            }
        }
        if (!res_line.empty()) {
            result.emplace_back(res_line);
            res_line.clear();
        }
    }

    validate_range(result);
    return result;
}

#if 0
/*!
 * \brief Converts lines in internal format into a Polygons object representing these lines.
 *
 * \param lines[in] The lines that will be converted.
 * \return All lines of the \p lines object as a Polygons object.
 */
[[nodiscard]] static Polylines convert_internal_to_lines(LineInformations lines)
{
    Polylines result;
    for (LineInformation line : lines) {
        Polyline path;
        for (auto point_data : line)
            path.points.emplace_back(point_data.first);
        result.emplace_back(std::move(path));
    }
    validate_range(result);
    return result;
}
#endif

/*!
 * \brief Evaluates if a point has to be added now. Required for a split_lines call in generate_initial_areas().
 *
 * \param current_layer[in] The layer on which the point lies, point and its status.
 * \return whether the point is valid.
 */
[[nodiscard]] static bool evaluate_point_for_next_layer_function(
    const TreeModelVolumes &volumes, const TreeSupportSettings &config,
    size_t current_layer, const std::pair<Point, LineStatus> &p)
{
    using AvoidanceType = TreeModelVolumes::AvoidanceType;
    const bool min_xy_dist = config.xy_distance > config.xy_min_distance;
    if (! contains(volumes.getAvoidance(config.getRadius(0), current_layer - 1, p.second == LineStatus::TO_BP_SAFE ? AvoidanceType::FastSafe : AvoidanceType::Fast, false, min_xy_dist), p.first))
        return true;
    if (config.support_rests_on_model && (p.second != LineStatus::TO_BP && p.second != LineStatus::TO_BP_SAFE))
        return ! contains(
            p.second == LineStatus::TO_MODEL_GRACIOUS || p.second == LineStatus::TO_MODEL_GRACIOUS_SAFE ?
                volumes.getAvoidance(config.getRadius(0), current_layer - 1, p.second == LineStatus::TO_MODEL_GRACIOUS_SAFE ? AvoidanceType::FastSafe : AvoidanceType::Fast, true, min_xy_dist) :
                volumes.getCollision(config.getRadius(0), current_layer - 1, min_xy_dist),
            p.first);
    return false;
}

/*!
 * \brief Evaluates which points of some lines are not valid one layer below and which are. Assumes all points are valid on the current layer. Validity is evaluated using supplied lambda.
 *
 * \param lines[in] The lines that have to be evaluated.
 * \param evaluatePoint[in] The function used to evaluate the points.
 * \return A pair with which points are still valid in the first slot and which are not in the second slot.
 */
template<typename EvaluatePointFn>
[[nodiscard]] static std::pair<LineInformations, LineInformations> split_lines(const LineInformations &lines, EvaluatePointFn evaluatePoint)
{
    // assumes all Points on the current line are valid

    LineInformations keep;
    LineInformations set_free;
    for (const std::vector<std::pair<Point, LineStatus>> &line : lines) {
        bool            current_keep = true;
        LineInformation resulting_line;
        for (const std::pair<Point, LineStatus> &me : line) {
            if (evaluatePoint(me) != current_keep) {
                if (! resulting_line.empty())
                    (current_keep ? &keep : &set_free)->emplace_back(std::move(resulting_line));
                current_keep = !current_keep;
            }
            resulting_line.emplace_back(me);
        }
        if (! resulting_line.empty())
            (current_keep ? &keep : &set_free)->emplace_back(std::move(resulting_line));
    }
    validate_range(keep);
    validate_range(set_free);
    return std::pair<std::vector<std::vector<std::pair<Point, LineStatus>>>, std::vector<std::vector<std::pair<Point, LineStatus>>>>(keep, set_free);
}

// Ported from CURA's PolygonUtils::getNextPointWithDistance()
// Sample a next point at distance "dist" from start_pt on polyline segment (start_idx, start_idx + 1).
// Returns sample point and start index of its segment on polyline if such sample exists.
static std::optional<std::pair<Point, size_t>> polyline_sample_next_point_at_distance(const Points &polyline, const Point &start_pt, size_t start_idx, double dist)
{
    const double                dist2  = sqr(dist);
    const auto                  dist2i = int64_t(dist2);
    const auto eps    = scaled<double>(0.01);

    for (size_t i = start_idx + 1; i < polyline.size(); ++ i) {
        const Point p1 = polyline[i];
        if ((p1 - start_pt).cast<int64_t>().squaredNorm() >= dist2i) {
            // The end point is outside the circle with center "start_pt" and radius "dist".
            const Point p0  = polyline[i - 1];
            Vec2d       v   = (p1 - p0).cast<double>();
            double      l2v = v.squaredNorm();
            if (l2v < sqr(eps)) {
                // Very short segment.
                Point c = (p0 + p1) / 2;
                if (std::abs((start_pt - c).cast<double>().norm() - dist) < eps)
                    return std::pair<Point, size_t>{ c, i - 1 };
                else
                    continue;
            }
            Vec2d p0f = (start_pt - p0).cast<double>();
            // Foot point of start_pt into v.
            Vec2d foot_pt = v * (p0f.dot(v) / l2v);
            // Vector from foot point of "start_pt" to "start_pt".
            Vec2d xf = p0f - foot_pt;
            // Squared distance of "start_pt" from the ray (p0, p1).
            double l2_from_line = xf.squaredNorm();
            // Squared distance of an intersection point of a circle with center at the foot point.
            if (double l2_intersection = dist2 - l2_from_line;
                l2_intersection > - SCALED_EPSILON) {
                // The ray (p0, p1) touches or intersects a circle centered at "start_pt" with radius "dist".
                // Distance of the circle intersection point from the foot point.
                l2_intersection = std::max(l2_intersection, 0.);
                if ((v - foot_pt).cast<double>().squaredNorm() >= l2_intersection) {
                    // Intersection of the circle with the segment (p0, p1) is on the right side (close to p1) from the foot point.
                    Point p = p0 + (foot_pt + v * sqrt(l2_intersection / l2v)).cast<coord_t>();
                    validate_range(p);
                    return std::pair<Point, size_t>{ p, i - 1 };
                }
            }
        }
    }
    return {};
}

/*!
 * \brief Eensures that every line segment is about distance in length. The resulting lines may differ from the original but all points are on the original
 *
 * \param input[in] The lines on which evenly spaced points should be placed.
 * \param distance[in] The distance the points should be from each other.
 * \param min_points[in] The amount of points that have to be placed. If not enough can be placed the distance will be reduced to place this many points.
 * \return A Polygons object containing the evenly spaced points. Does not represent an area, more a collection of points on lines.
 */
Polylines ensure_maximum_distance_polyline(const Polylines &input, double distance, size_t min_points)
{
    Polylines result;
    for (Polyline part : input) {
        if (part.empty())
            continue;

        double len = length(part.points);
        Polyline line;
        double current_distance = std::max(distance, scaled<double>(0.1));
        if (len < 2 * distance && min_points <= 1)
        {
            // Insert the opposite point of the first one.
            //FIXME pretty expensive
            Polyline pl(part);
            pl.clip_end(len / 2);
            line.points.emplace_back(pl.points.back());
        }
        else
        {
            size_t optimal_end_index = part.size() - 1;

            if (part.front() == part.back()) {
                size_t optimal_start_index = 0;
                // If the polyline was a polygon, there is a high chance it was an overhang. Overhangs that are <60� tend to be very thin areas, so lets get the beginning and end of them and ensure that they are supported.
                // The first point of the line will always be supported, so rotate the order of points in this polyline that one of the two corresponding points that are furthest from each other is in the beginning.
                // The other will be manually added (optimal_end_index)
                coord_t max_dist2_between_vertecies = 0;
                for (size_t idx = 0; idx < part.size() - 1; ++ idx) {
                    for (size_t inner_idx = 0; inner_idx < part.size() - 1; inner_idx++) {
                        if ((part[idx] - part[inner_idx]).cast<double>().squaredNorm() > max_dist2_between_vertecies) {
                            optimal_start_index = idx;
                            optimal_end_index = inner_idx;
                            max_dist2_between_vertecies = (part[idx] - part[inner_idx]).cast<double>().squaredNorm();
                        }
                    }
                }
                std::rotate(part.begin(), part.begin() + optimal_start_index, part.end() - 1);
                part[part.size() - 1] = part[0]; // restore that property that this polyline ends where it started.
                optimal_end_index = (part.size() + optimal_end_index - optimal_start_index - 1) % (part.size() - 1);
            }
            // The walk below keeps its points the distance at least from those placed, the far end among them, so its
            // last step before the far end would be anything up to twice the distance: a tip short of an end of an
            // overhang. Shortened to divide the way to the far end evenly, the distance keeps every step of a straight
            // line within it. Along an outline the steps cut the corners, and the last one may still be longer.
            double way = 0.;
            for (size_t i = 0; i < optimal_end_index; ++ i)
                way += (part[i + 1] - part[i]).cast<double>().norm();
            if (way > current_distance)
                current_distance = std::max(scaled<double>(0.1), way / std::ceil(way / current_distance));

            while (line.size() < min_points && current_distance >= scaled<double>(0.1))
            {
                line.clear();
                Point current_point = part[0];
                line.points.emplace_back(part[0]);
                if (min_points > 1 || (part[0] - part[optimal_end_index]).cast<double>().norm() > current_distance)
                    line.points.emplace_back(part[optimal_end_index]);
                size_t current_index = 0;
                std::optional<std::pair<Point, size_t>> next_point;
                double next_distance = current_distance;
                // Get points so that at least min_points are added and they each are current_distance away from each other. If that is impossible, decrease current_distance a bit.
                // The input are lines, that means that the line from the last to the first vertex does not have to exist, so exclude all points that are on this line!
                while ((next_point = polyline_sample_next_point_at_distance(part.points, current_point, current_index, next_distance))) {
                    // Not every point that is distance away, is valid, as it may be much closer to another point. This is especially the case when the overhang is very thin.
                    // So this ensures that the points are actually a certain distance from each other.
                    // This assurance is only made on a per polygon basis, as different but close polygon may not be able to use support below the other polygon.
                    double min_distance_to_existing_point = std::numeric_limits<double>::max();
                    for (Point p : line)
                        min_distance_to_existing_point = std::min(min_distance_to_existing_point, (p - next_point->first).cast<double>().norm());
                    // The steps are taken straight, while the distance divides the way along the line, which a jog of the
                    // line lengthens, so the last point before the far end may lie a little closer to it.
                    if (min_distance_to_existing_point >= 0.95 * current_distance) {
                        // viable point was found. Add to possible result.
                        line.points.emplace_back(next_point->first);
                        current_point = next_point->first;
                        current_index = next_point->second;
                        next_distance = current_distance;
                    } else {
                        if (current_point == next_point->first) {
                            // In case a fixpoint is encountered, better aggressively overcompensate so the code does not become stuck here...
                            BOOST_LOG_TRIVIAL(warning) << "Tree Support: Encountered a fixpoint in polyline_sample_next_point_at_distance. This is expected to happen if the distance (currently " << next_distance <<
                                ") is smaller than 100";
                            tree_supports_show_error("Encountered issue while placing tips. Some tips may be missing."sv, true);
                            if (next_distance > 2 * current_distance)
                                // This case should never happen, but better safe than sorry.
                                break;
                            next_distance += current_distance;
                            continue;
                        }
                        // if the point was too close, the next possible viable point is at least distance-min_distance_to_existing_point away from the one that was just checked.
                        next_distance = std::max(current_distance - min_distance_to_existing_point, scaled<double>(0.1));
                        current_point = next_point->first;
                        current_index = next_point->second;
                    }
                }
                current_distance *= 0.9;
            }
        }
        result.emplace_back(std::move(line));
    }
    validate_range(result);
    return result;
}

/*!
 * \brief Returns Polylines representing the (infill) lines that will result in slicing the given area
 *
 * \param area[in] The area that has to be filled with infill.
 * \param roof[in] Whether the roofing or regular support settings should be used.
 * \param layer_idx[in] The current layer index.
 * \param support_infill_distance[in] The distance that should be between the infill lines.
 * \param phase[in] The phase of an interlaced interface pattern, as the interface IDs are assigned only after all roofs are collected.
 * \param base_interface[in] Whether the roof is a base interface.
 *
 * \return A Polygons object that represents the resulting infill lines.
 */
[[nodiscard]] static Polylines generate_support_infill_lines(
    // Polygon to fill in with a zig-zag pattern supporting an overhang.
    const Polygons          &polygon,
    const SupportParameters &support_params,
    bool roof, LayerIndex layer_idx, coord_t support_infill_distance, size_t phase = 0, bool base_interface = false)
{
#if 0
    Polygons gaps;
    // as we effectivly use lines to place our supportPoints we may use the Infill class for it, while not made for it it works perfect

    const EFillMethod pattern = roof ? config.roof_pattern : config.support_pattern;

//    const bool zig_zaggify_infill = roof ? pattern == EFillMethod::ZIG_ZAG : config.zig_zaggify_support;
    const bool connect_polygons = false;
    constexpr coord_t support_roof_overlap = 0;
    constexpr size_t infill_multiplier = 1;
    constexpr coord_t outline_offset = 0;
    const int support_shift = roof ? 0 : support_infill_distance / 2;
    const size_t wall_line_count = include_walls && !roof ? config.support_wall_count : 0;
    const Point infill_origin;
    constexpr Polygons* perimeter_gaps = nullptr;
    constexpr bool use_endpieces = true;
    const bool connected_zigzags = roof ? false : config.connect_zigzags;
    const size_t zag_skip_count = roof ? 0 : config.zag_skip_count;
    constexpr coord_t pocket_size = 0;
    std::vector<AngleRadians> angles = roof ? config.support_roof_angles : config.support_infill_angles;
    std::vector<VariableWidthLines> toolpaths;

    const coord_t z = config.getActualZ(layer_idx);
    int divisor = static_cast<int>(angles.size());
    int index = ((layer_idx % divisor) + divisor) % divisor;
    const AngleRadians fill_angle = angles[index];
    Infill roof_computation(pattern, true /* zig_zaggify_infill */, connect_polygons, polygon,
        roof ? config.support_roof_line_width : config.support_line_width, support_infill_distance, support_roof_overlap, infill_multiplier,
        fill_angle, z, support_shift, config.resolution, wall_line_count, infill_origin,
        perimeter_gaps, connected_zigzags, use_endpieces, false /* skip_some_zags */, zag_skip_count, pocket_size);
    Polygons polygons;
    Polygons lines;
    roof_computation.generate(toolpaths, polygons, lines, config.settings);
    append(lines, to_polylines(polygons));
    return lines;
#else
//    const bool connected_zigzags = roof ? false : config.connect_zigzags;
//    const int support_shift = roof ? 0 : support_infill_distance / 2;

    // Base-interface paths also use interface spacing; only their eventual
    // extrusion flow belongs to the base filament.
    const Flow &flow = roof ? support_params.support_material_interface_flow : support_params.support_material_flow;
    const InfillPattern pattern = base_interface ?
        (support_params.top_interface_density > 0.95 || support_params.with_sheath ? ipRectilinear : ipSupportBase) :
        roof ? support_params.contact_fill_pattern : support_params.organic_tip_fill_pattern;
    std::unique_ptr<Fill> filler(Fill::new_from_type(pattern));
    FillParams             fill_params;

    filler->layer_id = layer_idx;
    filler->spacing  = flow.spacing();
    filler->angle    = support_params.base_angle;
    if (roof) {
        // Match the final support filler: fixed world origin and no implicit layer alternation.
        filler->set_bounding_box(BoundingBox(Point(-scale_(1.), -scale_(1.)), Point(scale_(1.), scale_(1.))));
        filler->fixed_angle = true;
        filler->angle = support_params.support_interface_angle(phase);
    }

    // ORCA: use top-specific interface density after separating top/bottom settings.
    fill_params.density     = float(roof ? support_params.top_interface_density : scaled<float>(filler->spacing) / (scaled<float>(filler->spacing) + float(support_infill_distance)));
    fill_params.dont_adjust = true;

    Polylines out;
    for (ExPolygon &expoly : union_ex(polygon)) {
        // The surface type does not matter.
        assert(area(expoly) > 0.);
#ifdef TREE_SUPPORT_SHOW_ERRORS_WIN32
        if (area(expoly) <= 0.)
            ::MessageBoxA(nullptr, "TreeSupport infill negative area", "Bug detected!", MB_OK | MB_SYSTEMMODAL | MB_SETFOREGROUND | MB_ICONWARNING);
#endif // TREE_SUPPORT_SHOW_ERRORS_WIN32
        assert(intersecting_edges(to_polygons(expoly)).empty());
        check_self_intersections(expoly, "generate_support_infill_lines");
        Surface surface(stInternal, std::move(expoly));
        try {
            Polylines pl = filler->fill_surface(&surface, fill_params);
            if (roof && !base_interface && support_params.top_interface_density >= 1.) {
                Polygons material;
                for (const Polyline &line : pl)
                    append(material, organic_bead(line, flow.scaled_width()));
                append(pl, organic_interface_gap_paths(surface.expolygon, union_(material), flow.scaled_width()));
            }
            assert(pl.empty() || get_extents(surface.expolygon).inflated(SCALED_EPSILON).contains(get_extents(pl)));
#ifdef TREE_SUPPORT_SHOW_ERRORS_WIN32
            if (! pl.empty() && ! get_extents(surface.expolygon).inflated(SCALED_EPSILON).contains(get_extents(pl)))
                ::MessageBoxA(nullptr, "TreeSupport infill failure", "Bug detected!", MB_OK | MB_SYSTEMMODAL | MB_SETFOREGROUND | MB_ICONWARNING);
#endif // TREE_SUPPORT_SHOW_ERRORS_WIN32
            append(out, std::move(pl));
        } catch (InfillFailedException &) {
        }
    }
    validate_range(out);
    return out;
#endif
}

/*!
 * \brief Unions two Polygons. Ensures that if the input is non empty that the output also will be non empty.
 * \param first[in] The first Polygon.
 * \param second[in] The second Polygon.
 * \return The union of both Polygons
 */
[[nodiscard]] static Polygons safe_union(const Polygons first, const Polygons second = {})
{
    // unionPolygons can slowly remove Polygons under certain circumstances, because of rounding issues (Polygons that have a thin area).
    // This does not cause a problem when actually using it on large areas, but as influence areas (representing centerpoints) can be very thin, this does occur so this ugly workaround is needed
    // Here is an example of a Polygons object that will loose vertices when unioning, and will be gone after a few times unionPolygons was called:
    /*
    Polygons example;
    Polygon exampleInner;
    exampleInner.add(Point(120410,83599));//A
    exampleInner.add(Point(120384,83643));//B
    exampleInner.add(Point(120399,83618));//C
    exampleInner.add(Point(120414,83591));//D
    exampleInner.add(Point(120423,83570));//E
    exampleInner.add(Point(120419,83580));//F
    example.add(exampleInner);
    for(int i=0;i<10;i++){
         log("Iteration %d Example area: %f\n",i,area(example));
         example=example.unionPolygons();
    }
*/

    Polygons result;
    if (! first.empty() || ! second.empty()) {
        result = union_(first, second);
        if (result.empty()) {
            BOOST_LOG_TRIVIAL(debug) << "Caught an area destroying union, enlarging areas a bit.";
            // just take the few lines we have, and offset them a tiny bit. Needs to be offsetPolylines, as offset may aleady have problems with the area.
            result = union_(offset(to_polylines(first), scaled<float>(0.002), jtMiter, 1.2), offset(to_polylines(second), scaled<float>(0.002), jtMiter, 1.2));
        }
    }

    return result;
}

/*!
 * \brief Offsets (increases the area of) a polygons object in multiple steps to ensure that it does not lag through over a given obstacle.
 * \param me[in] Polygons object that has to be offset.
 * \param distance[in] The distance by which me should be offset. Expects values >=0.
 * \param collision[in] The area representing obstacles.
 * \param last_step_offset_without_check[in] The most it is allowed to offset in one step.
 * \param min_amount_offset[in] How many steps have to be done at least. As this uses round offset this increases the amount of vertices, which may be required if Polygons get very small. Required as arcTolerance is not exposed in offset, which should result with a similar result.
 * \return The resulting Polygons object.
 */
[[nodiscard]] static Polygons safe_offset_inc(const Polygons& me, coord_t distance, const Polygons& collision, coord_t safe_step_size, coord_t last_step_offset_without_check, size_t min_amount_offset)
{
    bool do_final_difference = last_step_offset_without_check == 0;
    Polygons ret = safe_union(me); // ensure sane input

    // Trim the collision polygons with the region of interest for diff() efficiency.
    Polygons collision_trimmed_buffer;
    auto collision_trimmed = [&collision_trimmed_buffer, &collision, &ret, distance]() -> const Polygons& {
        if (collision_trimmed_buffer.empty() && ! collision.empty())
            collision_trimmed_buffer = ClipperUtils::clip_clipper_polygons_with_subject_bbox(collision, get_extents(ret).inflated(std::max((coord_t)0, distance) + SCALED_EPSILON));
        return collision_trimmed_buffer;
    };

    if (distance == 0)
        return do_final_difference ? diff(ret, collision_trimmed()) : union_(ret);
    if (safe_step_size < 0 || last_step_offset_without_check < 0) {
        BOOST_LOG_TRIVIAL(warning) << "Offset increase got invalid parameter!";
        tree_supports_show_error("Negative offset distance... How did you manage this ?"sv, true);
        return do_final_difference ? diff(ret, collision_trimmed()) : union_(ret);
    }

    // At fine layer heights a branch moves only a few microns per layer. Scale the arc and
    // simplification tolerances with the offset, so that rounding removes at most a fraction
    // of the movement. Offsets of 0.16 and 0.12 mm reach the fixed 10 and 15 micron tolerances.
    const float  arc_tolerance      = std::clamp(float(distance) / 16.f, scaled<float>(0.0005), scaled<float>(0.01));
    const double simplify_tolerance = std::min(scaled<double>(0.015), double(distance) / 8.);
    coord_t step_size = safe_step_size;
    int     steps = distance > last_step_offset_without_check ? (distance - last_step_offset_without_check) / step_size : 0;
    if (distance - steps * step_size > last_step_offset_without_check) {
        if ((steps + 1) * step_size <= distance)
            // This will be the case when last_step_offset_without_check >= safe_step_size
            ++ steps;
        else
            do_final_difference = true;
    }
    if (steps + (distance < last_step_offset_without_check || (distance % step_size) != 0) < int(min_amount_offset) && min_amount_offset > 1) {
        // yes one can add a bool as the standard specifies that a result from compare operators has to be 0 or 1
        // reduce the stepsize to ensure it is offset the required amount of times
        // Substeps cannot be smaller than one scaled-coordinate unit. Derive
        // their count from that representable step without exceeding distance.
        step_size = std::min(safe_step_size, std::max<coord_t>(1, distance / min_amount_offset));
        steps = distance / step_size;
    }
    // offset in steps
    for (int i = 0; i < steps; ++ i) {
        ret = diff(offset(ret, step_size, jtRound, arc_tolerance), collision_trimmed());
        // ensure that if many offsets are done the performance does not suffer extremely by the new vertices of jtRound.
        if (i % 10 == 7)
            ret = polygons_simplify(ret, simplify_tolerance);
    }
    // offset the remainder
    float last_offset = distance - steps * step_size;
    if (last_offset > SCALED_EPSILON)
        ret = offset(ret, distance - steps * step_size, jtRound, arc_tolerance);
    ret = polygons_simplify(ret, simplify_tolerance);

    if (do_final_difference)
        ret = diff(ret, collision_trimmed());
    return union_(ret);
}

// A roof on the bed under the roofs over it: the disc a tip gets there, see
// RichInterfacePlacer::add_points_along_lines(), or an interface layer, see organic_take_bed_interfaces().
struct BedRoof {
    Polygons polygons;
    size_t   dtt_roof;
};

class RichInterfacePlacer : public InterfacePlacer {
public:
    RichInterfacePlacer(
        const InterfacePlacer        &interface_placer,
        const TreeModelVolumes       &volumes,
        bool                          force_tip_to_roof,
        size_t                        num_support_layers,
        std::vector<SupportElements> &move_bounds,
        std::vector<BedRoof>         &bed_roofs)
    :
        InterfacePlacer(interface_placer),
        volumes(volumes), force_tip_to_roof(force_tip_to_roof), move_bounds(move_bounds), bed_roofs(bed_roofs)
    {
        m_already_inserted.assign(num_support_layers, {});
        this->min_xy_dist = this->config.xy_distance > this->config.xy_min_distance;
        m_base_radius = scaled<coord_t>(0.01);
        m_base_circle = Polygon{ make_circle(m_base_radius, SUPPORT_TREE_CIRCLE_RESOLUTION) };

    }
    const TreeModelVolumes                             &volumes;
    // Whether roofs are enabled, which forces the tips up to them.
    const bool                                          force_tip_to_roof;
    bool                                                min_xy_dist;

    struct PendingRoof {
        Polygons                     polygons;
        size_t                       layer_idx;
        size_t                       dtt_roof;
    };
    struct PendingTip {
        std::pair<Point, LineStatus> point;
        LayerIndex                   insert_layer;
        size_t                       dont_move_until;
        bool                         roof;
        size_t                       roof_recovery_dtt;
        bool                         skip_ovalisation;
    };
    // Roofs and tips of one overhang layer. Overhang layers are processed in parallel and a tip may be dropped
    // in favor of a nearby one inserted earlier, so they are collected here and committed in overhang layer order
    // to keep the result independent of thread timing.
    struct Placement {
        std::vector<PendingRoof>     roofs;
        std::vector<PendingTip>      tips;
        std::vector<BedRoof>         bed_roofs;
    };

    void commit(Placement &&placement)
    {
        for (PendingRoof &roof : placement.roofs)
            this->add_roof_unguarded(std::move(roof.polygons), roof.layer_idx, roof.dtt_roof);
        append(bed_roofs, std::move(placement.bed_roofs));
        for (const PendingTip &tip : placement.tips)
            add_point_as_influence_area(tip);
    }

public:
    // called by sample_overhang_area()
    void add_points_along_lines(
        Placement           &placement,
        // Insert points (tree tips or top contact interfaces) along these lines.
        LineInformations    lines,
        // Start at this layer.
        LayerIndex          insert_layer_idx,
        // Insert this number of interface layers.
        size_t              roof_tip_layers,
        // True if an interface is already generated above these lines.
        size_t              supports_roof_layers,
        // The element tries to not move until this dtt is reached.
        size_t              dont_move_until)
    {
        validate_range(lines);
        // A disc of roof at the top of each tip.
        const auto tip_roofs = [this](const LineInformations &tips) {
            Polygons roofs;
            for (const LineInformation &line : tips)
                //FIXME sweep the tip radius along the line?
                for (const std::pair<Point, LineStatus> &p : line) {
                    Polygon roof_circle{ m_base_circle };
                    roof_circle.scale(config.min_radius / m_base_radius);
                    roof_circle.translate(p.first);
                    roofs.emplace_back(std::move(roof_circle));
                }
            return roofs;
        };
        // Add tip area as roof (happens when minimum roof area > minimum tip area) if possible
        size_t dtt_roof_tip;
        for (dtt_roof_tip = 0; dtt_roof_tip < roof_tip_layers && insert_layer_idx - dtt_roof_tip >= 1; ++ dtt_roof_tip) {
            size_t this_layer_idx = insert_layer_idx - dtt_roof_tip;
            const size_t roof_recovery_depth = dtt_roof_tip + supports_roof_layers;
            auto evaluateRoofWillGenerate = [&](const std::pair<Point, LineStatus> &p) {
                //FIXME Vojtech: The circle is just shifted, it has a known size, the infill should fit all the time!
    #if 0
                Polygon roof_circle;
                for (Point corner : base_circle)
                    roof_circle.points.emplace_back(p.first + corner * config.min_radius);
                return !generate_support_infill_lines({ roof_circle }, config, true, insert_layer_idx - dtt_roof_tip, config.support_roof_line_distance).empty();
    #else
                return true;
    #endif
            };

            {
                std::pair<LineInformations, LineInformations> split =
                    // keep all lines that are still valid on the next layer
                    split_lines(lines, [this, this_layer_idx](const std::pair<Point, LineStatus> &p)
                        { return evaluate_point_for_next_layer_function(volumes, config, this_layer_idx, p); });
                LineInformations points = std::move(split.second);
                // Not all roofs are guaranteed to actually generate lines, so filter these out and add them as points.
                split = split_lines(split.first, evaluateRoofWillGenerate);
                lines = std::move(split.first);
                append(points, split.second);
                // add all points that would not be valid
                for (const LineInformation &line : points)
                    for (const std::pair<Point, LineStatus> &point_data : line)
                        placement.tips.push_back({ point_data, LayerIndex(this_layer_idx),
                            // don't move until
                            roof_tip_layers - dtt_roof_tip,
                            // supports roof
                            roof_recovery_depth > 0,
                            // recovered roof/contact depth for this slice
                            roof_recovery_depth,
                            // disable ovalization
                            false });
            }

            // add all tips as roof to the roof storage
            placement.roofs.push_back({ tip_roofs(lines), this_layer_idx, roof_recovery_depth });
        }

        const size_t roof_recovery_depth = dtt_roof_tip + supports_roof_layers;
        // Under roofs on every layer over the first a tip has no branch to print there: one more disc of roof stands on
        // the bed, but where the flange prints, see organic_place_bed_roofs(). A raft prints that layer itself.
        if (roof_recovery_depth > 0 && insert_layer_idx == LayerIndex(dtt_roof_tip) && config.raft_layers.empty() &&
            ! lines.empty())
            placement.bed_roofs.push_back({ tip_roofs(lines),
                std::min(roof_recovery_depth, support_parameters.num_top_interface_layers) });
        for (const LineInformation &line : lines) {
            // If a line consists of enough tips, the assumption is that it is not a single tip, but part of a simulated support pattern.
            // Ovalisation should be disabled for these to improve the quality of the lines when tip_diameter=line_width
            bool disable_ovalistation = config.min_radius < 3 * config.support_line_width && roof_tip_layers == 0 && dtt_roof_tip == 0 && line.size() > 5;
            for (const std::pair<Point, LineStatus> &point_data : line)
                placement.tips.push_back({ point_data, insert_layer_idx - LayerIndex(dtt_roof_tip),
                    // don't move until
                    dont_move_until > dtt_roof_tip ? dont_move_until - dtt_roof_tip : 0,
                    // supports roof
                    roof_recovery_depth > 0,
                    // recovered roof/contact depth for this slice
                    roof_recovery_depth,
                    disable_ovalistation });
        }
    }

private:
    // called by this->commit()
    void add_point_as_influence_area(const PendingTip &tip)
    {
        const Point &position = tip.point.first;
        const LineStatus status = tip.point.second;
        bool to_bp = status == LineStatus::TO_BP || status == LineStatus::TO_BP_SAFE;
        bool gracious = to_bp || status == LineStatus::TO_MODEL_GRACIOUS || status == LineStatus::TO_MODEL_GRACIOUS_SAFE;
        bool safe_radius = status == LineStatus::TO_BP_SAFE || status == LineStatus::TO_MODEL_GRACIOUS_SAFE;
        if (! config.support_rests_on_model && ! to_bp) {
            BOOST_LOG_TRIVIAL(warning) << "Tried to add an invalid support point";
            tree_supports_show_error("Unable to add tip. Some overhang may not be supported correctly."sv, true);
            return;
        }
        // normalize the point a bit to also catch points which are so close that inserting it would achieve nothing
        if (m_already_inserted[tip.insert_layer].emplace(position / ((config.min_radius + 1) / 10)).second) {
            Polygons circle{ m_base_circle };
            circle.front().translate(position);
            static constexpr const size_t dtt = 0;
            SupportElementState state;
            state.target_height = tip.insert_layer;
            state.target_position = position;
            state.next_position = position;
            state.layer_idx = tip.insert_layer;
            state.effective_radius_height = dtt;
            state.to_buildplate = to_bp;
            state.distance_to_top = dtt;
            state.result_on_layer = position;
            assert(state.result_on_layer_is_set());
            state.increased_to_model_radius = 0;
            state.to_model_gracious = gracious;
            state.elephant_foot_increases = 0;
            state.use_min_xy_dist = min_xy_dist;
            state.supports_roof = tip.roof;
            state.dont_move_until = tip.dont_move_until;
            state.can_use_safe_radius = safe_radius;
            state.set_pending_roof_recovery(force_tip_to_roof ? tip.dont_move_until : 0, tip.roof_recovery_dtt);
            state.skip_ovalisation = tip.skip_ovalisation;
            move_bounds[tip.insert_layer].emplace_back(state, std::move(circle));
        }
    }

    // Outputs
    std::vector<SupportElements>                       &move_bounds;
    // The discs of roof on the bed under the tips.
    std::vector<BedRoof>                               &bed_roofs;

    // Temps
    coord_t m_base_radius;
    Polygon                                       m_base_circle;

    std::vector<std::unordered_set<Point, PointHash>>   m_already_inserted;
};

// The area of the raft contact, the first layer of the object grown by the expansion of the raft.
static Polygons raft_contact_area(const PrintObject &print_object)
{
    const ExPolygons &lslices   = print_object.get_layer(0)->lslices;
    const double      expansion = print_object.config().raft_expansion.value;
    return expansion > 0 ? expand(lslices, scaled<float>(expansion)) : to_polygons(lslices);
}

int generate_raft_contact(
    const PrintObject               &print_object,
    const TreeSupportSettings       &config,
    InterfacePlacer                 &interface_placer)
{
    int raft_contact_layer_idx = -1;
    if (print_object.has_raft() && print_object.layer_count() > 0) {
        // Produce raft contact layer outside of the tree support loop, so that no trees will be generated for the raft contact layer.
        // Raft layers supporting raft contact interface will be produced by the classic raft generator.
        // Find the raft contact layer.
        raft_contact_layer_idx = int(config.raft_layers.size()) - 1;
        while (raft_contact_layer_idx > 0 && config.raft_layers[raft_contact_layer_idx] > print_object.slicing_parameters().raft_contact_top_z + EPSILON)
            -- raft_contact_layer_idx;
        // Create the raft contact layer.
        interface_placer.add_roof_unguarded(raft_contact_area(print_object), raft_contact_layer_idx, 0);
    }
    return raft_contact_layer_idx;
}

void finalize_raft_contact(
    const PrintObject               &print_object,
    const int                        raft_contact_layer_idx,
    SupportGeneratorLayersPtr       &top_contacts,
    std::vector<SupportElements>    &move_bounds)
{
    if (raft_contact_layer_idx >= 0) {
        const size_t first_tree_layer = print_object.slicing_parameters().raft_layers() - 1;
        // Remove tree tips that start below the raft contact,
        // remove interface layers below the raft contact.
        for (size_t i = 0; i < first_tree_layer; ++i) {
            top_contacts[i] = nullptr;
            move_bounds[i].clear();
        }
        if (raft_contact_layer_idx >= 0 && print_object.config().raft_expansion.value > 0) {
            // If any tips at first_tree_layer now are completely inside the expanded raft layer, remove them as well before they are propagated to the ground.
            Polygons &raft_polygons = top_contacts[raft_contact_layer_idx]->polygons;
            EdgeGrid::Grid grid(get_extents(raft_polygons).inflated(SCALED_EPSILON));
            grid.create(raft_polygons, Polylines{}, coord_t(scale_(10.)));
            SupportElements &first_layer_move_bounds = move_bounds[first_tree_layer];
            double threshold = scaled<double>(print_object.config().raft_expansion.value) * 2.;
            first_layer_move_bounds.erase(std::remove_if(first_layer_move_bounds.begin(), first_layer_move_bounds.end(),
                [&grid, threshold](const SupportElement &el) {
                    coordf_t dist;
                    if (grid.signed_distance_edges(el.state.result_on_layer, threshold, dist)) {
                        assert(std::abs(dist) < threshold + SCALED_EPSILON);
                        // Support point is inside the expanded raft, remove it.
                        return dist < - 0.;
                    }
                    return false;
                }), first_layer_move_bounds.end());
    #if 0
            // Remove the remaining tips from the raft: Closing operation on tip circles.
            if (! first_layer_move_bounds.empty()) {
                const double eps = 0.1;
                // All tips supporting this layer are expected to have the same radius.
                double       radius = support_element_radius(config, first_layer_move_bounds.front());
                // Connect the tips with the following closing radius.
                double       closing_distance = radius;
                Polygon      circle = make_circle(radius + closing_distance, eps);
                Polygons     circles;
                circles.reserve(first_layer_move_bounds.size());
                for (const SupportElement &el : first_layer_move_bounds) {
                    circles.emplace_back(circle);
                    circles.back().translate(el.state.result_on_layer);
                }
                raft_polygons = diff(raft_polygons, offset(union_(circles), - closing_distance));
            }
    #endif
        }
    }
}

Polylines organic_roof_tips(const Polygons &area, const coord_t line_width, const coord_t tip_radius, const coord_t connect_length)
{
    // A corner this sharp or sharper gets a tip of its own.
    static constexpr double max_corner_angle = 0.75 * M_PI;
    // Tips stand at least their diameter and a line apart, so their discs and the beads around them stay apart.
    const coord_t min_distance = 2 * tip_radius + line_width;
    const coord_t spacing      = std::max(connect_length, min_distance);
    // Inside a hexagonal lattice no point lies farther than spacing / sqrt(3) from a node. Elsewhere a tip is added
    // farther than cover from all others, and so never closer to them than min_distance.
    const double cover = std::max(0.7 * double(spacing), double(min_distance));
    // The distance to the nearest tip, up to 1.5 spacing.
    struct PointAccessor {
        const Point *operator()(const Point &pt) const { return &pt; }
    };
    ClosestPointInRadiusLookup<Point, PointAccessor> tips_placed(coord_t(1.5 * double(spacing)));
    auto nearest = [&tips_placed](const Point &p) {
        const auto [tip, distance2] = tips_placed.find(p);
        return tip == nullptr ? std::numeric_limits<double>::max() : std::sqrt(distance2);
    };
    Polylines out;
    // Add p to line unless it lies closer than min_distance to a tip.
    auto place = [&](Polyline &line, const Point &p) {
        if (nearest(p) < double(min_distance))
            return;
        tips_placed.insert(p);
        line.points.push_back(p);
    };

    const Polygons inner = offset(area, -0.5f * float(line_width), jtMiter, 3.);
    // An area whose inset outline lies within two lines of the disc of one tip in its middle gets just that tip. A larger
    // one gets several, between which the interface bridges, rather than one it would overhang far.
    if (! inner.empty()) {
        double     weight = 0.;
        Vec2d      centre = Vec2d::Zero();
        for (const ExPolygon &part : union_ex(inner)) {
            const double a = part.area();
            centre += a * part.contour.centroid().cast<double>();
            weight += a;
        }
        if (weight > 0.) {
            const Point middle = (centre / weight).cast<coord_t>();
            bool        covers = contains(inner, middle);
            for (const Polygon &ring : inner)
                for (const Point &p : ring.points)
                    covers &= (p - middle).cast<double>().norm() <= double(tip_radius + 2 * line_width);
            if (covers)
                return { Polyline(Points{ middle }) };
        }
    }
    // Tips of the outline moved to the middle of two of its points.
    Points merged;
    // Along the outline, a point closer than min_distance to a tip, across a part of the area narrower than that or on
    // an edge shorter than that, moves the tip to the middle of the two, from where it reaches both. So a strip too
    // narrow for two rows of tips gets one row along its middle rather than one along an edge. A tip moves once, and
    // not to a middle outside the area or closer than min_distance to another tip. Returns whether p got a tip.
    auto place_on_outline = [&](Polyline &line, const Point &p) {
        const auto [tip, distance2] = tips_placed.find(p);
        if (tip == nullptr || distance2 >= sqr(double(min_distance))) {
            place(line, p);
            return true;
        }
        const Point other   = *tip;
        const Point between = (p + other) / 2;
        if (std::find(merged.begin(), merged.end(), other) != merged.end() || ! contains(inner, between))
            return false;
        tips_placed.erase(other);
        if (nearest(between) < double(min_distance)) {
            tips_placed.insert(other);
            return false;
        }
        tips_placed.insert(between);
        merged.push_back(between);
        auto move = [&other, &between](Polyline &tips) {
            const auto it = std::find(tips.points.begin(), tips.points.end(), other);
            if (it != tips.points.end())
                *it = between;
            return it != tips.points.end();
        };
        if (! move(line))
            for (Polyline &tips : out)
                if (move(tips))
                    break;
        return true;
    };
    for (const Polygon &ring : inner) {
        const size_t n = ring.size();
        if (n < 3)
            continue;
        std::vector<double> arc(n + 1, 0.);
        for (size_t i = 0; i < n; ++ i)
            arc[i + 1] = arc[i] + (ring[(i + 1) % n] - ring[i]).cast<double>().norm();
        const double length = arc[n];
        auto point_at = [&](double s) {
            s = std::fmod(s, length);
            const size_t i = std::min<size_t>(n - 1, std::upper_bound(arc.begin(), arc.end(), s) - arc.begin() - 1);
            const double t = arc[i + 1] > arc[i] ? (s - arc[i]) / (arc[i + 1] - arc[i]) : 0.;
            return Point(ring[i] + ((ring[(i + 1) % n] - ring[i]).cast<double>() * t).cast<coord_t>());
        };
        // Tips at the sharp convex corners, then evenly between them, at most spacing and at least min_distance apart.
        // The offset leaves the area on the left of both its contours and its holes, so it is convex where they turn left.
        std::vector<double> stops;
        Polyline            line;
        for (size_t i = 0; i < n; ++ i) {
            const Vec2d a = (ring[i] - ring[(i + n - 1) % n]).cast<double>();
            const Vec2d b = (ring[(i + 1) % n] - ring[i]).cast<double>();
            if (M_PI - std::atan2(cross2(a, b), a.dot(b)) <= max_corner_angle && place_on_outline(line, ring[i]))
                stops.push_back(arc[i]);
        }
        if (stops.empty()) {
            stops.push_back(0.);
            place_on_outline(line, ring.front());
        }
        for (size_t i = 0; i < stops.size(); ++ i) {
            const double from = stops[i], to = i + 1 < stops.size() ? stops[i + 1] : stops.front() + length;
            const size_t steps = std::max(size_t(std::ceil((to - from) / double(spacing))), size_t(1));
            const size_t fit   = std::max(size_t(std::floor((to - from) / double(min_distance))), size_t(1));
            const size_t parts = std::min(steps, fit);
            for (size_t k = 1; k < parts; ++ k)
                place_on_outline(line, point_at(from + (to - from) * double(k) / double(parts)));
        }
        if (! line.empty())
            out.push_back(std::move(line));
    }
    if (out.empty())
        return out;

    // Points of a horizontal line through the parts of polygons, step apart and on a grid of step shifted by shift.
    auto row_points = [](const Polygons &polygons, const BoundingBox &bbox, const coord_t y, const double step, const double shift) {
        Points points;
        for (const Polyline &span : intersection_pl(Polylines{ Polyline(Point(bbox.min.x() - 1, y), Point(bbox.max.x() + 1, y)) }, polygons)) {
            const coord_t x0 = std::min(span.front().x(), span.back().x()), x1 = std::max(span.front().x(), span.back().x());
            for (double x = std::ceil((x0 - shift) / step) * step + shift; x <= x1; x += step)
                points.emplace_back(coord_t(std::llround(x)), y);
        }
        return points;
    };
    // A hexagonal lattice in the object's coordinates, so that the tips of flat overhangs stacked above each other
    // line up, at least half the spacing inside the outline.
    const Polygons core = offset(inner, -0.5f * float(spacing));
    if (! core.empty()) {
        const BoundingBox bbox = get_extents(core);
        const double      row  = double(spacing) * std::sqrt(3.) / 2.;
        for (long r = long(std::floor(bbox.min.y() / row)); r <= long(std::ceil(bbox.max.y() / row)); ++ r) {
            Polyline line;
            for (const Point &p : row_points(core, bbox, coord_t(std::llround(r * row)), double(spacing), (r & 1) ? 0.5 * double(spacing) : 0.))
                place(line, p);
            if (! line.empty())
                out.push_back(std::move(line));
        }
    }

    // Fill the gaps between the outline and the lattice: while a point of the area lies farther than cover from all
    // tips, put a tip at the farthest one. A point more than the spacing inside the lattice lies within spacing / sqrt(3)
    // of a node, so only the band along the outline is tested, at points an eighth of the spacing apart. Tips are looked
    // for up to 1.5 spacing away, farther than the outline tips leave a point of the band; a point with none that close
    // counts as the farthest.
    const Polygons   band = diff(inner, offset(core, -float(spacing)));
    struct Gap { Point position; double distance; };
    std::vector<Gap> gaps;
    if (! band.empty()) {
        const BoundingBox bbox = get_extents(band);
        const double      step = double(spacing) / 8.;
        for (long r = long(std::floor(bbox.min.y() / step)); r <= long(std::ceil(bbox.max.y() / step)); ++ r)
            for (const Point &p : row_points(band, bbox, coord_t(std::llround(r * step)), step, 0.))
                if (const double distance = nearest(p); distance > cover)
                    gaps.push_back({ p, distance });
    }
    Polyline fill;
    while (! gaps.empty()) {
        const Point tip = std::max_element(gaps.begin(), gaps.end(), [](const Gap &l, const Gap &r) { return l.distance < r.distance; })->position;
        place(fill, tip);
        for (Gap &gap : gaps)
            gap.distance = std::min(gap.distance, (gap.position - tip).cast<double>().norm());
        gaps.erase(std::remove_if(gaps.begin(), gaps.end(), [cover](const Gap &gap) { return gap.distance <= cover; }), gaps.end());
    }
    if (! fill.points.empty())
        out.push_back(std::move(fill));
    return out;
}

// Called by generate_initial_areas(), used in parallel by multiple layers.
// Produce
// 1) Maximum num_support_roof_layers roof (top interface & contact) layers.
// 2) Tree tips supporting either the roof layers or the object itself.
// num_support_roof_layers should always be respected:
// If the requested roof/contact stack cannot be generated directly, the affected tree tips
// carry explicit pending roof recovery metadata so the sliced branch geometry can later be
// promoted back to top contacts / interfaces at the correct contact depth.
void sample_overhang_area(
    // Area to support
    Polygons                           &&overhang_area,
    // If true, then the overhang_area is likely large and wide, thus it is worth to try
    // to cover it with continuous interfaces supported by zig-zag patterned tree tips.
    const bool                           large_horizontal_roof,
    // Index of the top suport layer generated by this function.
    const size_t                         layer_idx,
    // Maximum number of roof (contact, interface) layers between the overhang and tree tips to be generated.
    const size_t                         num_support_roof_layers,
    //
    const coord_t                        connect_length,
    // Configuration classes
    const TreeSupportMeshGroupSettings& mesh_group_settings,
    // Configuration
    RichInterfacePlacer& interface_placer,
    // Output
    RichInterfacePlacer::Placement& placement, const Polygons *roof_target = nullptr)
{
    // Assumption is that roof will support roof further up to avoid a lot of unnecessary branches. Each layer down it is checked whether the roof area
    // is still large enough to be a roof and aborted as soon as it is not. This part was already reworked a few times, and there could be an argument
    // made to change it again if there are actual issues encountered regarding supporting roofs.
    // Main problem is that some patterns change each layer, so just calculating points and checking if they are still valid an layer below is not useful,
    // as the pattern may be different one layer below. Same with calculating which points are now no longer being generated as result from
    // a decreasing roof, as there is no guarantee that a line will be above these points. Implementing a separate roof support behavior
    // for each pattern harms maintainability as it very well could be >100 LOC
    auto roof_tips = [&interface_placer, connect_length](const Polygons &area) {
        return organic_roof_tips(area, interface_placer.config.support_line_width, interface_placer.config.min_radius, connect_length);
    };
    // The final interface ID is assigned after all roofs have been collected.
    // Validate both possible interlaced phases instead of guessing from model Z.
    const size_t contact_phases = interface_placer.support_parameters.support_interface_pattern == smipRectilinearInterlaced ? 2 : 1;
    // The lines of the interface layer depth layers below the overhang.
    auto roof_lines = [&](const Polygons &area, size_t depth, size_t phase) {
        return generate_support_infill_lines(area, interface_placer.support_parameters, true, LayerIndex(layer_idx - depth),
            mesh_group_settings.support_roof_line_distance, phase, interface_placer.is_top_base_interface(depth));
    };
    auto roof_printable = [&](const Polygons &area, size_t depth) {
        for (size_t phase = 0; phase < contact_phases; ++phase)
            if (roof_lines(area, depth, phase).empty()) return false;
        return true;
    };

    LineInformations        overhang_lines;
    // Track how many top contact / interface layers were already generated.
    size_t                  dtt_roof             = 0;
    size_t                  layer_generation_dtt = 0;

    if (large_horizontal_roof) {
        assert(num_support_roof_layers > 0);
        // Sometimes roofs could be empty as the pattern does not generate lines if the area is narrow enough (i am looking at you, concentric infill).
        // To catch these cases the added roofs are saved to be evaluated later.
        std::vector<Polygons>   added_roofs(num_support_roof_layers);
        std::vector<Polygons>   routing_roofs(num_support_roof_layers);
        Polygons                last_overhang = overhang_area;
        for (dtt_roof = 0; dtt_roof < num_support_roof_layers && layer_idx - dtt_roof >= 1; ++ dtt_roof) {
            // here the roof is handled. If roof can not be added the branches will try to not move instead
            Polygons forbidden_next;
            {
                const bool min_xy_dist = interface_placer.config.xy_distance > interface_placer.config.xy_min_distance;
                const Polygons &forbidden_next_raw = interface_placer.config.support_rests_on_model ?
                    interface_placer.volumes.getCollision(interface_placer.config.getRadius(0), layer_idx - (dtt_roof + 1), min_xy_dist) :
                    interface_placer.volumes.getAvoidance(interface_placer.config.getRadius(0), layer_idx - (dtt_roof + 1), TreeModelVolumes::AvoidanceType::Fast, false, min_xy_dist);
                // prevent rounding errors down the line
                //FIXME maybe use SafetyOffset::Yes at the following diff() instead?
                forbidden_next = offset(union_ex(forbidden_next_raw), scaled<float>(0.005), jtMiter, 1.2);
            }
            Polygons overhang_area_next = diff(overhang_area, forbidden_next);
            if (area(overhang_area_next) < mesh_group_settings.minimum_roof_area) {
                // Next layer down the roof area would be to small so we have to insert our roof support here.
                if (dtt_roof > 0) {
                    size_t dtt_before = dtt_roof - 1;
                    // Produce support head points supporting an interface layer.
                    overhang_lines = split_lines(
                        convert_lines_to_internal(interface_placer.volumes, interface_placer.config,
                            roof_tips(last_overhang), layer_idx - dtt_before),
                        [&interface_placer, layer_idx, dtt_before](const std::pair<Point, LineStatus> &p)
                            { return evaluate_point_for_next_layer_function(interface_placer.volumes, interface_placer.config, layer_idx - dtt_before, p); })
                        .first;
                }
                break;
            }
            routing_roofs[dtt_roof] = overhang_area;
            added_roofs[dtt_roof] = overhang_area;
            if (roof_target != nullptr && dtt_roof == 0) {
                // Only the top contact follows the physical overhang. Lower
                // interface layers may reach real anchors within the routing roof.
                Polygons target = intersection(overhang_area, *roof_target);
                const ExPolygons source_parts = union_ex(target);
                const coord_t width = interface_placer.support_parameters.support_material_interface_flow.scaled_width();
                const bool dense = interface_placer.support_parameters.top_interface_density >= 1.;
                // A dense contact covers the core of each part and the axes of its parts too thin for a core.
                std::vector<std::pair<Polygons, Polylines>> obligations(dense ? source_parts.size() : 0);
                for (size_t i = 0; i < obligations.size(); ++i)
                    obligations[i] = { offset(to_polygons(source_parts[i]), -double(width)), organic_contact_axes(source_parts[i], width) };
                std::vector<size_t> all_parts(source_parts.size());
                std::iota(all_parts.begin(), all_parts.end(), size_t(0));
                const bool loop_pattern = interface_placer.support_parameters.contact_fill_pattern == ipSpiralInset ||
                    interface_placer.support_parameters.contact_fill_pattern == ipConcentric;
                // The material the contact lines of each phase lay over a candidate, none if a phase lays no line.
                auto contact_material = [&](const Polygons &candidate) -> std::optional<std::vector<Polygons>> {
                    std::vector<Polygons> materials;
                    for (size_t phase = 0; phase < contact_phases; ++phase) {
                        const Polylines lines = roof_lines(candidate, 0, phase);
                        if (lines.empty()) return std::nullopt;
                        Polygons material;
                        for (const Polyline &line : lines)
                            append(material, organic_bead(line, width));
                        materials.push_back(union_(material));
                    }
                    return materials;
                };
                // What a contact leaves bare in its worst phase: any edge of the cores or end of the axes, then the
                // area of the cores.
                using Deficit = std::pair<bool, double>;
                // Fixed-width loops can leave intrinsic interior pores. Validate
                // the core boundary and thin requests against the final union:
                // merging expanded islands changes a loop pattern's path.
                auto contact_deficit = [&](const std::vector<Polygons> &materials,
                                           const std::vector<size_t> &parts) -> std::optional<Deficit> {
                    Polygons core;
                    Polylines thin_core;
                    if (dense)
                        for (size_t i : parts) {
                            if (obligations[i].first.empty() && obligations[i].second.empty()) return std::nullopt;
                            append(core, obligations[i].first);
                            append(thin_core, obligations[i].second);
                        }
                    Deficit deficit{ false, 0. };
                    for (const Polygons &material : materials) {
                        if (!dense) {
                            // A broad island must not hide an empty neighbour.
                            // Preserve sparse gaps, but require physical contact
                            // with each original solid component.
                            for (size_t i : parts)
                                if (area(intersection(to_polygons(source_parts[i]), material)) <= 0.) return std::nullopt;
                            continue;
                        }
                        // The axis of a sharp corner runs on where the corner is narrower than a bead, so up to two
                        // lines of it may stay bare. A longer bare arm is left to tips.
                        const Polylines ends = diff_pl(thin_core, material);
                        if (std::any_of(ends.begin(), ends.end(),
                                [width](const Polyline &end) { return end.length() > 2. * double(width); }))
                            return std::nullopt;
                        const Polygons missing = diff(core, material);
                        if (!loop_pattern && !missing.empty()) return std::nullopt;
                        // The loops leave specks where they turn at the corners of a core. A bare place half a bead
                        // wide is a strip along its edge instead.
                        const Polylines edge = loop_pattern ? diff_pl(to_polylines(core), material) : Polylines{};
                        if (!edge.empty() && !intersection_pl(edge, opening(missing, 0.25f * float(width),
                                0.25f * float(width) + scaled<float>(0.01), jtRound, SCALED_EPSILON)).empty())
                            return std::nullopt;
                        deficit = std::max(deficit, Deficit{ !ends.empty() || !edge.empty(), area(missing) });
                    }
                    return deficit;
                };
                auto candidate_deficit = [&](const Polygons &candidate,
                                             const std::vector<size_t> &parts) -> std::optional<Deficit> {
                    const std::optional<std::vector<Polygons>> materials = contact_material(candidate);
                    return materials ? contact_deficit(*materials, parts) : std::nullopt;
                };
                std::optional<Deficit> deficit = candidate_deficit(target, all_parts);
                if (!deficit || *deficit > Deficit{ false, 0. }) {
                    // Bound any pattern clearance by the bead radius and the
                    // existing legal roof. Never trade a whole contact boundary
                    // for a smaller total missing area in the interior.
                    Polygons bounded = intersection(overhang_area,
                        offset(target, 0.5 * width, jtRound, SCALED_EPSILON));
                    const std::optional<Deficit> bounded_deficit = candidate_deficit(bounded, all_parts);
                    if (bounded_deficit && (!deficit || *bounded_deficit < *deficit)) {
                        target = std::move(bounded);
                        deficit = bounded_deficit;
                    }
                }
                // A part the contact cannot hold, such as a speck beside a broad overhang, loses its own contact rather
                // than the roof of the others, and rests on the interface below, as an overhang that the lines of a
                // sparse interface miss does.
                std::vector<size_t> held;
                if (const std::optional<std::vector<Polygons>> materials = !deficit && source_parts.size() > 1 ?
                        contact_material(target) : std::nullopt)
                    for (size_t i : all_parts)
                        if (contact_deficit(*materials, { i }))
                            held.push_back(i);
                if (!held.empty() && held.size() < source_parts.size()) {
                    Polygons kept;
                    for (size_t i : held)
                        append(kept, to_polygons(source_parts[i]));
                    if (const std::optional<Deficit> kept_deficit = candidate_deficit(kept, held)) {
                        target  = std::move(kept);
                        deficit = kept_deficit;
                    }
                }
                // Do not consume a depth for a non-covering roof. The original
                // routing snapshot is restored before pending tips are inserted.
                added_roofs[dtt_roof] = deficit ? std::move(target) : Polygons{};
            }
            last_overhang   = std::move(overhang_area);
            overhang_area = std::move(overhang_area_next);
        }

        layer_generation_dtt = std::max(dtt_roof, size_t(1)) - 1; // 1 inside max and -1 outside to avoid underflow. layer_generation_dtt=dtt_roof-1 if dtt_roof!=0;
        // if the roof should be valid, check that the area does generate lines. This is NOT guaranteed.
        if (dtt_roof != 0)
            for (size_t idx = 0; idx < dtt_roof; idx++) {
                // check for every roof area that it has resulting lines. Remember idx 1 means the 2. layer of roof => higher idx == lower layer
                // The lines of a contact over a roof target were checked above, which left it empty where they failed.
                if (idx == 0 && roof_target != nullptr ? added_roofs[0].empty() : !roof_printable(added_roofs[idx], idx)) {
                    overhang_lines.clear();
                    overhang_area = std::move(routing_roofs[idx]);
                    dtt_roof = idx;
                    layer_generation_dtt = std::max(dtt_roof, size_t(1)) - 1;
                    break;
                }
            }
        added_roofs.erase(added_roofs.begin() + dtt_roof, added_roofs.end());
        for (size_t idx = 0; idx < added_roofs.size(); ++ idx)
            if (! added_roofs[idx].empty())
                placement.roofs.push_back({ std::move(added_roofs[idx]), layer_idx - idx, idx });
    }

    if (overhang_lines.empty()) {
        // support_line_width to form a line here as otherwise most will be unsupported. Technically this violates branch distance, but not only is this the only reasonable choice,
        // but it ensures consistant behaviour as some infill patterns generate each line segment as its own polyline part causing a similar line forming behaviour.
        // This is not doen when a roof is above as the roof will support the model and the trees only need to support the roof
        bool supports_roof = dtt_roof > 0;
        bool continuous_tips = !supports_roof && large_horizontal_roof;
        // Orca: Tips under an interface follow its outline and a lattice inside, rather than the interface lines sampled
        // along each line, which leave corners and every other row end at an edge without a tip.
        const Polylines infill_lines = supports_roof ? Polylines{} :
            generate_support_infill_lines(overhang_area, interface_placer.support_parameters, false,
                layer_idx - layer_generation_dtt, mesh_group_settings.support_tree_branch_distance);
        Polylines polylines = supports_roof ? roof_tips(overhang_area) :
            ensure_maximum_distance_polyline(infill_lines,
                continuous_tips ? interface_placer.config.min_radius / 2 : connect_length, 1);
        size_t point_count = 0;
        for (const Polyline &poly : polylines)
            point_count += poly.size();
        // The fewest points the outline of an area is sampled with.
        auto min_support_points = [connect_length](const Polygons &area) -> size_t {
            return std::max(coord_t(1), std::min(coord_t(3), coord_t(total_length(area) / connect_length)));
        };
        // Orca: organic_roof_tips() places the tips of a small interface itself, so under one the outline is sampled only
        // where it places none, in an area narrower than a line.
        if (supports_roof ? point_count == 0 : point_count <= min_support_points(overhang_area)) {
            // add the outer wall (of the overhang) to ensure it is correct supported instead. Try placing the support points in a way that they fully support the outer wall, instead of just the with half of the support line width.
            // I assume that even small overhangs are over one line width wide, so lets try to place the support points in a way that the full support area generated from them
            // will support the overhang (if this is not done it may only be half). This WILL NOT be the case when supporting an angle of about < 60 degrees so there is a fallback,
            // as some support is better than none.
            Polygons reduced_overhang_area = offset(union_ex(overhang_area), -interface_placer.config.support_line_width / 2.2, jtMiter, 1.2);
            polylines = ensure_maximum_distance_polyline(
                to_polylines(
                    ! reduced_overhang_area.empty() &&
                        area(offset(diff_ex(overhang_area, reduced_overhang_area), std::max(interface_placer.config.support_line_width, connect_length), jtMiter, 1.2)) < sqr(scaled<double>(0.001)) ?
                    reduced_overhang_area :
                    overhang_area),
                connect_length, min_support_points(overhang_area));
        } else if (! supports_roof) {
            // Orca: An arm of the overhang too narrow for the lines, beside a spot wide enough for them, gets its own
            // tips along its middle, from where it lies farther from the lines than they lie from each other.
            const coord_t line_width = interface_placer.config.support_line_width;
            const coord_t reach =
                std::max(connect_length / 2, mesh_group_settings.support_tree_branch_distance + line_width);
            const Polygons near_lines = offset(infill_lines, float(reach), jtRound, scaled<double>(0.01), etOpenRound);
            for (const ExPolygon &arm : union_ex(diff(overhang_area, near_lines)))
                if (get_extents(arm).size().maxCoeff() > line_width) {
                    // The axis is run on beyond the ends of the arm.
                    const Polylines axes = intersection_pl(arm.medial_axis(0., 2. * double(reach)), arm);
                    append(polylines, ensure_maximum_distance_polyline(axes.empty() ? to_polylines(arm) : axes,
                        connect_length, min_support_points(to_polygons(arm))));
                }
        }
        overhang_lines = convert_lines_to_internal(interface_placer.volumes, interface_placer.config, polylines, layer_idx - dtt_roof);
    }

    assert(dtt_roof <= layer_idx);
    if (dtt_roof >= layer_idx && large_horizontal_roof)
        // Reached buildplate when generating contact, interface and base interface layers.
        placement.roofs.push_back({ std::move(overhang_area), 0, std::min(dtt_roof, interface_placer.support_parameters.num_top_interface_layers) });
    else {
        // normal trees have to be generated
        const bool roof_enabled = num_support_roof_layers > 0;
        interface_placer.add_points_along_lines(
            placement,
            // Sample along these lines
            overhang_lines,
            // First layer index to insert the tree tips or interfaces.
            layer_idx - dtt_roof,
            // Remaining roof tip layers.
            interface_placer.force_tip_to_roof ? num_support_roof_layers - dtt_roof : 0,
            // Supports roof already? How many roof layers were already produced above these tips?
            dtt_roof,
            // Don't move until the following distance to top is reached.
            roof_enabled ? num_support_roof_layers - dtt_roof : 0);
    }
}

// The region of a layer closed to contacts.
static Polygons forbidden_contact_area(
    size_t layer_idx, const TreeModelVolumes &volumes, const TreeSupportSettings &config)
{
    using AvoidanceType = TreeModelVolumes::AvoidanceType;
    const bool min_xy_dist = config.xy_distance > config.xy_min_distance;
    const Polygons &relevant_forbidden_raw = config.support_rests_on_model ?
        volumes.getCollision(config.getRadius(0), layer_idx, min_xy_dist) :
        volumes.getAvoidance(config.getRadius(0), layer_idx, AvoidanceType::Fast, false, min_xy_dist);
    // Keep placed points away from rounding at the forbidden boundary.
    return offset(union_ex(relevant_forbidden_raw), scaled<float>(0.005), jtMiter, 1.2);
}

// Grows the part of an overhang open to contacts towards what the tips there can't reach.
static Polygons grow_contact_area(
    Polygons regular, const Polygons &overhang_raw, const Polygons &forbidden, size_t layer_idx,
    const TreeModelVolumes &volumes, const TreeSupportSettings &config, coord_t extra_outset,
    coord_t circle_length_to_half_linewidth_change)
{
    // Do not grow portions already within half a line of the admissible region.
    Polygons remaining_overhang = intersection(
        diff(overhang_raw, offset(union_ex(regular), config.support_line_width * 0.5, jtMiter, 1.2)), forbidden);

    // Compensate for the tip radius in steps while retaining collision clearance.
    for (coord_t extra_total_offset_acc = 0; ! remaining_overhang.empty() && extra_total_offset_acc + config.support_line_width / 8 < extra_outset; ) {
        const coord_t offset_current_step = std::min(
            extra_total_offset_acc + 2 * config.support_line_width > config.min_radius ?
                config.support_line_width / 8 :
                circle_length_to_half_linewidth_change,
            extra_outset - extra_total_offset_acc);
        extra_total_offset_acc += offset_current_step;
        const Polygons &raw_collision = volumes.getCollision(0, layer_idx, true);
        const coord_t   offset_step   = config.xy_min_distance + config.support_line_width;
        // Reducing the remaining overhang by the areas already supported.
        //FIXME 1.5 * extra_total_offset_acc seems to be too much, it may remove some remaining overhang without being supported at all.
        remaining_overhang = diff(remaining_overhang,
            safe_offset_inc(regular, 1.5 * extra_total_offset_acc, raw_collision, offset_step, 0, 1));
        // Extending the overhangs by the inflated remaining overhangs.
        regular = union_(regular, diff(
            safe_offset_inc(remaining_overhang, extra_total_offset_acc, raw_collision, offset_step, 0, 1), forbidden));
    }
    return regular;
}

/*!
 * \brief Creates the initial influence areas (that can later be propagated down) by placing them below the overhang.
 *
 * Generates Points where the Model should be supported and creates the areas where these points have to be placed.
 *
 * \param mesh[in] The mesh that is currently processed.
 * \param move_bounds[out] Storage for the influence areas.
 * \param storage[in] Background storage, required for adding roofs.
 */
static void generate_initial_areas(
    const PrintObject               &print_object,
    const TreeModelVolumes          &volumes,
    const TreeSupportSettings       &config,
    const std::vector<Polygons>     &overhangs, const std::vector<Polygons> &roof_targets,
    std::vector<SupportElements>    &move_bounds,
    InterfacePlacer                 &interface_placer,
    std::vector<BedRoof>            &bed_roofs,
    std::function<void()>            throw_on_cancel)
{
    TreeSupportMeshGroupSettings    mesh_group_settings(print_object);

    // To ensure z_distance_top_layers are left empty between the overhang (zeroth empty layer), the support has to be added z_distance_top_layers+1 layers below
    const size_t z_distance_delta = config.z_distance_top_layers + 1;

    const bool min_xy_dist = config.xy_distance > config.xy_min_distance;

#if 0
    if (mesh.overhang_areas.size() <= z_distance_delta)
        return;
#endif

    const coord_t connect_length = (config.support_line_width * 100. / mesh_group_settings.support_tree_top_rate) + std::max(2. * config.min_radius - 1.0 * config.support_line_width, 0.0);
    // As r*r=x*x+y*y (circle equation): If a circle with center at (0,0) the top most point is at (0,r) as in y=r.
    // This calculates how far one has to move on the x-axis so that y=r-support_line_width/2.
    // In other words how far does one need to move on the x-axis to be support_line_width/2 away from the circle line.
    // As a circle is round this length is identical for every axis as long as the 90 degrees angle between both remains.
    const coord_t circle_length_to_half_linewidth_change = config.min_radius < config.support_line_width ?
        config.min_radius / 2 :
        scale_(sqrt(sqr(unscale<double>(config.min_radius)) - sqr(unscale<double>(config.min_radius - config.support_line_width / 2))));
    // Extra support offset to compensate for larger tip radiis. Also outset a bit more when z overwrites xy, because supporting something with a part of a support line is better than not supporting it at all.
    //FIXME Vojtech: This is not sufficient for support enforcers to work.
    //FIXME There is no account for the support overhang angle.
    //FIXME There is no account for the width of the collision regions.
    // Not reduced without min_xy_dist: the lag insertion below that made up for it is disabled.
    const coord_t extra_outset = std::max(coord_t(0), config.min_radius - config.support_line_width / 2) + config.support_line_width / 2
        //FIXME this is a heuristic value for support enforcers to work.
//        + 10 * config.support_line_width;
        ;
    const size_t  num_support_roof_layers = mesh_group_settings.support_roof_layers;
    const bool    roof_enabled        = num_support_roof_layers > 0;
    // Every tip carries a roof. CuraEngine gives a tip smaller than the minimum roof area none, but a gentle slope
    // overhangs every layer by slivers too thin for a roof of their own, at fine layer heights thinner than an
    // interface line, so only its tips, a single one per layer under the tip of a horn, can carry its interface.
    const bool    force_tip_to_roof   = roof_enabled;
    size_t                                          num_support_layers;
    int                                             raft_contact_layer_idx;
    // Layers with their overhang regions.
    std::vector<std::pair<size_t, const Polygons*>>  raw_overhangs;

    {
        const size_t num_raft_layers     = config.raft_layers.size();
        const size_t first_support_layer = std::max(int(num_raft_layers) - int(z_distance_delta), 1);
        num_support_layers  = size_t(std::max(0, int(print_object.layer_count()) + int(num_raft_layers) - int(z_distance_delta)));
        raft_contact_layer_idx = generate_raft_contact(print_object, config, interface_placer);
        // Enumerate layers for which the support tips may be generated from overhangs above.
        raw_overhangs.reserve(num_support_layers > first_support_layer ? num_support_layers - first_support_layer : 0);
        for (size_t layer_idx = first_support_layer; layer_idx < num_support_layers; ++ layer_idx)
            if (const size_t overhang_idx = layer_idx + z_distance_delta; ! overhangs[overhang_idx].empty())
                raw_overhangs.push_back({ layer_idx, &overhangs[overhang_idx] });
    }

    RichInterfacePlacer rich_interface_placer{ interface_placer, volumes, force_tip_to_roof, num_support_layers,
        move_bounds, bed_roofs };
    // A fine-layer slope can lose every contact to XY clearance at a small top Z gap, each layer overhanging the one
    // below by a sliver within its clearance. Each part of an overhang with no room for a contact on its own layer is
    // retried on lower layers on its own, whether or not other parts of the layer find room, unless the ordinary
    // placement put a tip near that part, which a retried one would merge into at once. A tip is near it within twice
    // the XY distance and a branch radius around it, on a layer down to the lowest a retry puts its tips on, as many
    // roof layers below the lowest it goes to, or on a layer as near above it, clear of the model in between, so that
    // its branch comes down past the part; one standing over the model there comes down elsewhere, if at all. A branch
    // coming from farther above holds nothing of the part it passes. Recovering every blocked sliver beside existing
    // contacts adds redundant tips and swells branches, while a tip near one part of an overhang, or room another part
    // of the layer finds, keeps no other part of it, far from it, from its contacts.
    const size_t max_overhang_insert_lag = size_t(std::min({50., scaled<double>(3.) / double(config.layer_height),
        std::max(2., std::ceil(2. * double(config.xy_distance) /
            std::max(1., std::tan(mesh_group_settings.support_angle) * double(config.layer_height))))}));
    // The parts of the overhangs with no room for a contact on their own layer.
    std::vector<Polygons> blocked(raw_overhangs.size());
    const auto tip_near = [&](const Polygons &part, const size_t layer_idx) {
        const coord_t     distance = 2 * config.xy_distance + config.branch_radius;
        const Polygons    around   = offset(part, float(distance));
        const BoundingBox box      = get_extents(around);
        // The tips of an overhang lie as many layers below it as it has roof layers, see add_points_along_lines().
        const size_t down = max_overhang_insert_lag + num_support_roof_layers;
        const size_t end  = std::min(move_bounds.size(), layer_idx + size_t(distance / config.layer_height) + 1);
        for (size_t i = layer_idx > down ? layer_idx - down : 0; i < end; ++ i)
            for (const SupportElement &tip : move_bounds[i])
                if (const Point &at = tip.state.target_position; box.contains(at) && contains(around, at)) {
                    bool clear = true;
                    for (size_t below = layer_idx; clear && below < i; ++ below)
                        clear = ! contains(volumes.getCollision(0, LayerIndex(below), true), at);
                    if (clear)
                        return true;
                }
        return false;
    };

    for (const bool recover_contacts : {false, true}) {
        // The blocked parts of the overhangs to retry lower.
        std::vector<std::vector<Polygons>> retries(raw_overhangs.size());
        if (recover_contacts) {
            tbb::parallel_for(tbb::blocked_range<size_t>(0, raw_overhangs.size()), [&](const tbb::blocked_range<size_t> &range) {
                for (size_t raw_overhang_idx = range.begin(); raw_overhang_idx < range.end(); ++ raw_overhang_idx)
                    for (ExPolygon &part : union_ex(blocked[raw_overhang_idx]))
                        if (Polygons polygons = to_polygons(std::move(part)); ! tip_near(polygons, raw_overhangs[raw_overhang_idx].first))
                            retries[raw_overhang_idx].push_back(std::move(polygons));
            });
            if (std::all_of(retries.begin(), retries.end(), [](const std::vector<Polygons> &parts) { return parts.empty(); }))
                break;
        }
        std::vector<RichInterfacePlacer::Placement> placements(raw_overhangs.size());
        tbb::parallel_for(tbb::blocked_range<size_t>(0, raw_overhangs.size()),
            [&volumes, &config, &raw_overhangs, &mesh_group_settings, &roof_targets, z_distance_delta,
             roof_enabled, num_support_roof_layers, extra_outset, circle_length_to_half_linewidth_change, connect_length,
             &rich_interface_placer, &placements, max_overhang_insert_lag, recover_contacts, &blocked, &retries, &throw_on_cancel](const tbb::blocked_range<size_t> &range) {
            for (size_t raw_overhang_idx = range.begin(); raw_overhang_idx < range.end(); ++ raw_overhang_idx) {
                const size_t source_layer = raw_overhangs[raw_overhang_idx].first;
                RichInterfacePlacer::Placement &placement = placements[raw_overhang_idx];
                // A single layer may hold most of the overhangs, so its independent steps run side by side.
                const auto place = [&](const Polygons &overhang_raw) {
                    size_t   layer_idx = source_layer;
                    Polygons forbidden;
                    // The part of the overhang open to contacts, and the same grown.
                    Polygons inside;
                    Polygons overhang_regular;
                    const auto find_inside = [&]() {
                        inside = safe_offset_inc(overhang_raw, 0, forbidden,
                            config.min_radius * 1.75 + config.xy_min_distance, 0, 1);
                    };
                    const auto grow = [&]() {
                        overhang_regular = grow_contact_area(inside, overhang_raw, forbidden, layer_idx, volumes,
                            config, extra_outset, circle_length_to_half_linewidth_change);
                    };
                    // Appends the contacts of the parts in the order of the parts.
                    const auto sample = [&](const Polygons &overhang, bool is_roof) {
                        ExPolygons                                  parts = union_ex(overhang);
                        std::vector<RichInterfacePlacer::Placement> placed(parts.size());
                        tbb::parallel_for(size_t(0), parts.size(), [&](size_t i) {
                            sample_overhang_area(to_polygons(std::move(parts[i])), is_roof, layer_idx,
                                num_support_roof_layers, connect_length, mesh_group_settings, rich_interface_placer,
                                placed[i], is_roof ? &roof_targets[source_layer + z_distance_delta] : nullptr);
                            throw_on_cancel();
                        });
                        for (RichInterfacePlacer::Placement &part : placed) {
                            append(placement.roofs, std::move(part.roofs));
                            append(placement.tips, std::move(part.tips));
                            append(placement.bed_roofs, std::move(part.bed_roofs));
                        }
                    };
                    // Tries to support the overhang by dense interfaces for num_support_roof_layers, covering the
                    // bottom most one with tree tips.
                    Polygons   overhang_roofs;
                    const auto place_roofs = [&]() {
                        if (! roof_enabled)
                            return;
                        overhang_roofs = inside;
                        if (mesh_group_settings.minimum_support_area > 0)
                            remove_small(overhang_roofs, mesh_group_settings.minimum_roof_area);
                        sample(overhang_roofs, true);
                    };
                    if (recover_contacts) {
                        for (size_t lag = 0;; ++ lag, -- layer_idx) {
                            forbidden = forbidden_contact_area(layer_idx, volumes, config);
                            find_inside();
                            grow();
                            if (! overhang_regular.empty() || lag >= max_overhang_insert_lag || layer_idx <= 1 ||
                                ! diff(overhang_raw, forbidden).empty())
                                break;
                        }
                        throw_on_cancel();
                        place_roofs();
                    } else {
                        forbidden = forbidden_contact_area(layer_idx, volumes, config);
                        tbb::parallel_invoke(
                            [&]() {
                                for (ExPolygon &part : union_ex(overhang_raw))
                                    if (Polygons polygons = to_polygons(std::move(part));
                                        diff_clipped(polygons, forbidden).empty())
                                        append(blocked[raw_overhang_idx], std::move(polygons));
                            },
                            [&]() {
                                find_inside();
                                throw_on_cancel();
                                tbb::parallel_invoke(grow, place_roofs);
                            });
                    }
                    // Either the roof is not enabled, then these are all the overhangs to be supported,
                    // or roof is enabled and these are the thin overhangs at object slopes (not horizontal overhangs).
                    if (roof_enabled)
                        overhang_regular = diff(overhang_regular, overhang_roofs, ApplySafetyOffset::Yes);
                    if (mesh_group_settings.minimum_support_area > 0)
                        remove_small(overhang_regular, mesh_group_settings.minimum_support_area);
                    sample(overhang_regular, false);
                };
                if (! recover_contacts)
                    place(*raw_overhangs[raw_overhang_idx].second);
                else
                    for (const Polygons &part : retries[raw_overhang_idx])
                        place(part);
            }
        });
        // The tips and roofs of a pass are committed before the next one looks at them.
        for (RichInterfacePlacer::Placement &placement : placements)
            rich_interface_placer.commit(std::move(placement));
    }

    finalize_raft_contact(print_object, raft_contact_layer_idx, interface_placer.top_contacts_mutable(), move_bounds);
}

static unsigned int move_inside(const Polygons &polygons, Point &from, int distance = 0, int64_t maxDist2 = std::numeric_limits<int64_t>::max())
{
    Point  ret = from;
    double bestDist2 = std::numeric_limits<double>::max();
    auto   bestPoly = static_cast<unsigned int>(-1);
    bool   is_already_on_correct_side_of_boundary = false; // whether [from] is already on the right side of the boundary
    for (unsigned int poly_idx = 0; poly_idx < polygons.size(); ++ poly_idx) {
        const Polygon &poly = polygons[poly_idx];
        if (poly.size() < 2)
            continue;
        Point p0 = poly[poly.size() - 2];
        Point p1 = poly.back();
        // because we compare with vSize2 here (no division by zero), we also need to compare by vSize2 inside the loop
        // to avoid integer rounding edge cases
        bool projected_p_beyond_prev_segment = (p1 - p0).cast<int64_t>().dot((from - p0).cast<int64_t>()) >= (p1 - p0).cast<int64_t>().squaredNorm();
        for (const Point& p2 : poly) {
            // X = A + Normal(B-A) * (((B-A) dot (P-A)) / VSize(B-A));
            //   = A +       (B-A) *  ((B-A) dot (P-A)) / VSize2(B-A);
            // X = P projected on AB
            const Point& a = p1;
            const Point& b = p2;
            const Point& p = from;
            Vec2i64 ab = (b - a).cast<int64_t>();
            Vec2i64 ap = (p - a).cast<int64_t>();
            int64_t ab_length2 = ab.squaredNorm();
            if (ab_length2 <= 0) { //A = B, i.e. the input polygon had two adjacent points on top of each other.
                p1 = p2; //Skip only one of the points.
                continue;
            }
            int64_t dot_prod = ab.dot(ap);
            if (dot_prod <= 0) { // x is projected to before ab
                if (projected_p_beyond_prev_segment) {
                    //  case which looks like:   > .
                    projected_p_beyond_prev_segment = false;
                    Point& x = p1;

                    auto dist2 = (x - p).cast<int64_t>().squaredNorm();
                    if (dist2 < bestDist2) {
                        bestDist2 = dist2;
                        bestPoly = poly_idx;
                        if (distance == 0)
                            ret = x;
                        else {
                            Vec2d  abd   = ab.cast<double>();
                            Vec2d  p1p2  = (p1 - p0).cast<double>();
                            double lab   = abd.norm();
                            double lp1p2 = p1p2.norm();
                            // inward direction irrespective of sign of [distance]
                            Vec2d inward_dir = perp(abd * (scaled<double>(10.0) / lab) + p1p2 * (scaled<double>(10.0) / lp1p2));
                            // MM2INT(10.0) to retain precision for the eventual normalization
                            ret = x + (inward_dir * (distance / inward_dir.norm())).cast<coord_t>();
                            is_already_on_correct_side_of_boundary = inward_dir.dot((p - x).cast<double>()) * distance >= 0;
                        }
                    }
                } else {
                    projected_p_beyond_prev_segment = false;
                    p0 = p1;
                    p1 = p2;
                    continue;
                }
            } else if (dot_prod >= ab_length2) {
                // x is projected to beyond ab
                projected_p_beyond_prev_segment = true;
                p0 = p1;
                p1 = p2;
                continue;
            } else {
                // x is projected to a point properly on the line segment (not onto a vertex). The case which looks like | .
                projected_p_beyond_prev_segment = false;
                Point x = a + (ab.cast<double>() * (double(dot_prod) / double(ab_length2))).cast<coord_t>();
                auto dist2 = (p - x).cast<int64_t>().squaredNorm();
                if (dist2 < bestDist2) {
                    bestDist2 = dist2;
                    bestPoly = poly_idx;
                    if (distance == 0)
                        ret = x;
                    else {
                        Vec2d abd = ab.cast<double>();
                        Vec2d inward_dir = perp(abd * (distance / abd.norm())); // inward or outward depending on the sign of [distance]
                        ret = x + inward_dir.cast<coord_t>();
                        is_already_on_correct_side_of_boundary = inward_dir.dot((p - x).cast<double>()) >= 0;
                    }
                }
            }
            p0 = p1;
            p1 = p2;
        }
    }
    // when the best point is already inside and we're moving inside, or when the best point is already outside and we're moving outside
    if (is_already_on_correct_side_of_boundary) {
        if (bestDist2 < distance * distance)
            from = ret;
        else {
            // from = from; // original point stays unaltered. It is already inside by enough distance
        }
        return bestPoly;
    } else if (bestDist2 < maxDist2) {
        from = ret;
        return bestPoly;
    }
    return -1;
}

static Point move_inside_if_outside(const Polygons &polygons, Point from, int distance = 0, int64_t maxDist2 = std::numeric_limits<int64_t>::max())
{
    if (! contains(polygons, from))
        move_inside(polygons, from);
    return from;
}

/*!
 * \brief Checks if an influence area contains a valid subsection and returns the corresponding metadata and the new Influence area.
 *
 * Calculates an influence areas of the layer below, based on the influence area of one element on the current layer.
 * Increases every influence area by maximum_move_distance_slow. If this is not enough, as in we would change our gracious or to_buildplate status the influence areas are instead increased by maximum_move_distance_slow.
 * Also ensures that increasing the radius of a branch, does not cause it to change its status (like to_buildplate ). If this were the case, the radius is not increased instead.
 *
 * Warning: The used format inside this is different as the SupportElement does not have a valid area member. Instead this area is saved as value of the dictionary. This was done to avoid not needed heap allocations.
 *
 * \param settings[in] Which settings have to be used to check validity.
 * \param layer_idx[in] Number of the current layer.
 * \param parent[in] The metadata of the parents influence area.
 * \param relevant_offset[in] The maximal possible influence area. No guarantee regarding validity with current layer collision required, as it is ensured in-function!
 * \param to_bp_data[out] The part of the Influence area that can reach the buildplate.
 * \param to_model_data[out] The part of the Influence area that do not have to reach the buildplate. This has overlap with new_layer_data.
 * \param increased[out]  Area than can reach all further up support points. No assurance is made that the buildplate or the model can be reached in accordance to the user-supplied settings.
 * \param overspeed[in] How much should the already offset area be offset again. Usually this is 0.
 * \return A valid support element for the next layer regarding the calculated influence areas. Empty if no influence are can be created using the supplied influence area and settings.
 */
std::optional<SupportElementState> increase_single_area(
    const TreeModelVolumes      &volumes,
    const TreeSupportSettings   &config,
    const AreaIncreaseSettings  &settings,
    const LayerIndex             layer_idx,
    const SupportElement        &parent,
    const Polygons              &relevant_offset,
    Polygons                    &to_bp_data,
    Polygons                    &to_model_data,
    Polygons                    &increased,
    const coord_t                overspeed)
{
    SupportElementState current_elem{ SupportElementState::propagate_down(parent.state) };
    Polygons check_layer_data;
    if (settings.increase_radius)
        current_elem.effective_radius_height += 1;
    coord_t radius = support_element_collision_radius(config, current_elem);

    const auto _tiny_area_threshold = tiny_area_threshold();
    if (settings.move) {
        increased = relevant_offset;
        if (overspeed > 0) {
            coord_t safe_movement_distance =
                (current_elem.use_min_xy_dist ? config.xy_min_distance : config.xy_distance) +
                (std::min(config.z_distance_top_layers, config.z_distance_bottom_layers) > 0 ? config.min_feature_size : 0);
            // Orca:
            // safe_movement_distance is used as the safe_offset_inc() step, so keep it non-zero
            // to preserve branch movement with zero-clearance support settings.
            if (safe_movement_distance == 0)
                safe_movement_distance = scaled<coord_t>(0.1);
            // The difference to ensure that the result not only conforms to wall_restriction, but collision/avoidance is done later.
            // The higher last_safe_step_movement_distance comes exactly from the fact that the collision will be subtracted later.
            increased = safe_offset_inc(increased, overspeed, volumes.getWallRestriction(support_element_collision_radius(config, parent.state), layer_idx, parent.state.use_min_xy_dist),
                safe_movement_distance, safe_movement_distance + radius, 1);
        }
    } else
        // if no movement is done the areas keep parent area as no move == offset(0)
        increased = parent.influence_area;

    to_bp_data = safe_union(diff_clipped(increased, volumes.getAvoidance(radius, layer_idx - 1, settings.type, false, settings.use_min_distance)));
    if (! current_elem.to_buildplate && area(to_bp_data) > _tiny_area_threshold) {
        // mostly happening in the tip, but with merges one should check every time, just to be sure.
        current_elem.to_buildplate = true; // sometimes nodes that can reach the buildplate are marked as cant reach, tainting subtrees. This corrects it.
        BOOST_LOG_TRIVIAL(debug) << "Corrected taint leading to a wrong to model value on layer " << layer_idx - 1 << " targeting " <<
            current_elem.target_height << " with radius " << radius;
    }
    if (config.support_rests_on_model) {
        to_model_data = safe_union(diff_clipped(increased, volumes.getAvoidance(radius, layer_idx - 1, settings.type, true, settings.use_min_distance)));

        if (!current_elem.to_model_gracious) {
            if (area(to_model_data) >= _tiny_area_threshold) {
                current_elem.to_model_gracious = true;
                BOOST_LOG_TRIVIAL(debug) << "Corrected taint leading to a wrong non gracious value on layer " << layer_idx - 1 << " targeting " <<
                    current_elem.target_height << " with radius " << radius;
            } else
                // Cannot route to gracious areas. Push the tree away from object and route it down anyways.
                to_model_data = safe_union(diff_clipped(increased, volumes.getCollision(radius, layer_idx - 1, settings.use_min_distance)));
        }
    }

    check_layer_data = current_elem.to_buildplate ? to_bp_data : to_model_data;

    if (settings.increase_radius && area(check_layer_data) > _tiny_area_threshold) {
        auto validWithRadius = [&](coord_t next_radius) {
            if (volumes.ceilRadius(next_radius, settings.use_min_distance) <= volumes.ceilRadius(radius, settings.use_min_distance))
                return true;

            Polygons to_bp_data_2;
            if (current_elem.to_buildplate)
                // regular union as output will not be used later => this area should always be a subset of the safe_union one (i think)
                to_bp_data_2 = diff_clipped(increased, volumes.getAvoidance(next_radius, layer_idx - 1, settings.type, false, settings.use_min_distance));
            Polygons to_model_data_2;
            if (config.support_rests_on_model && !current_elem.to_buildplate)
                to_model_data_2 = diff_clipped(increased,
                    current_elem.to_model_gracious ?
                        volumes.getAvoidance(next_radius, layer_idx - 1, settings.type, true, settings.use_min_distance) :
                        volumes.getCollision(next_radius, layer_idx - 1, settings.use_min_distance));
            Polygons check_layer_data_2 = current_elem.to_buildplate ? to_bp_data_2 : to_model_data_2;
            return area(check_layer_data_2) > _tiny_area_threshold;
        };
        coord_t ceil_radius_before = volumes.ceilRadius(radius, settings.use_min_distance);

        if (support_element_collision_radius(config, current_elem) < config.increase_radius_until_radius && support_element_collision_radius(config, current_elem) < support_element_radius(config, current_elem)) {
            coord_t target_radius = std::min(support_element_radius(config, current_elem), config.increase_radius_until_radius);
            coord_t current_ceil_radius = volumes.getRadiusNextCeil(radius, settings.use_min_distance);

            while (current_ceil_radius < target_radius && validWithRadius(volumes.getRadiusNextCeil(current_ceil_radius + 1, settings.use_min_distance)))
                current_ceil_radius = volumes.getRadiusNextCeil(current_ceil_radius + 1, settings.use_min_distance);
            size_t resulting_eff_dtt = current_elem.effective_radius_height;
            while (resulting_eff_dtt + 1 < current_elem.distance_to_top &&
                config.getRadius(resulting_eff_dtt + 1, current_elem.elephant_foot_increases) <= current_ceil_radius &&
                config.getRadius(resulting_eff_dtt + 1, current_elem.elephant_foot_increases) <= support_element_radius(config, current_elem))
                ++ resulting_eff_dtt;
            current_elem.effective_radius_height = resulting_eff_dtt;
        }
        radius = support_element_collision_radius(config, current_elem);

        const coord_t foot_radius_increase = std::max(config.bp_radius_increase_per_layer - config.branch_radius_increase_per_layer, 0.0);
        // Is nearly all of the time 1, but sometimes an increase of 1 could cause the radius to become bigger than recommendedMinRadius,
        // which could cause the radius to become bigger than precalculated.
        double planned_foot_increase = foot_radius_increase > 0 ?
            std::min(1.0, double(config.recommendedMinRadius(layer_idx - 1, current_elem.distance_to_top) - support_element_radius(config, current_elem)) / foot_radius_increase) :
            0.;
//FIXME
        bool increase_bp_foot = planned_foot_increase > 0 && current_elem.to_buildplate;
//        bool increase_bp_foot = false;

        if (increase_bp_foot && support_element_radius(config, current_elem) >= config.branch_radius && support_element_radius(config, current_elem) >= config.increase_radius_until_radius)
            if (validWithRadius(config.getRadius(current_elem.effective_radius_height, current_elem.elephant_foot_increases + planned_foot_increase))) {
                current_elem.elephant_foot_increases += planned_foot_increase;
                radius = support_element_collision_radius(config, current_elem);
            }

        if (ceil_radius_before != volumes.ceilRadius(radius, settings.use_min_distance)) {
            if (current_elem.to_buildplate)
                to_bp_data = safe_union(diff_clipped(increased, volumes.getAvoidance(radius, layer_idx - 1, settings.type, false, settings.use_min_distance)));
            if (config.support_rests_on_model)
                to_model_data = safe_union(diff_clipped(increased,
                    current_elem.to_model_gracious ?
                        volumes.getAvoidance(radius, layer_idx - 1, settings.type, true, settings.use_min_distance) :
                        volumes.getCollision(radius, layer_idx - 1, settings.use_min_distance)
                ));
            check_layer_data = current_elem.to_buildplate ? to_bp_data : to_model_data;
            if (area(check_layer_data) < _tiny_area_threshold) {
                BOOST_LOG_TRIVIAL(debug) << "Lost area by doing catch up from " << ceil_radius_before << " to radius " <<
                    volumes.ceilRadius(support_element_collision_radius(config, current_elem), settings.use_min_distance);
                tree_supports_show_error("Area lost catching up radius. May not cause visible malformation."sv, true);
            }
        }
    }

    return area(check_layer_data) > _tiny_area_threshold ? std::optional<SupportElementState>(current_elem) : std::optional<SupportElementState>();
}

/*!
 * \brief Increases influence areas as far as required.
 *
 * Calculates influence areas of the layer below, based on the influence areas of the current layer.
 * Increases every influence area by maximum_move_distance_slow. If this is not enough, as in it would change the gracious or to_buildplate status, the influence areas are instead increased by maximum_move_distance.
 * Also ensures that increasing the radius of a branch, does not cause it to change its status (like to_buildplate ). If this were the case, the radius is not increased instead.
 *
 * Warning: The used format inside this is different as the SupportElement does not have a valid area member. Instead this area is saved as value of the dictionary. This was done to avoid not needed heap allocations.
 *
 * \param to_bp_areas[out] Influence areas that can reach the buildplate
 * \param to_model_areas[out] Influence areas that do not have to reach the buildplate. This has overlap with new_layer_data, as areas that can reach the buildplate are also considered valid areas to the model.
 * This redundancy is required if a to_buildplate influence area is allowed to merge with a to model influence area.
 * \param influence_areas[out] Area than can reach all further up support points. No assurance is made that the buildplate or the model can be reached in accordance to the user-supplied settings.
 * \param bypass_merge_areas[out] Influence areas ready to be added to the layer below that do not need merging.
 * \param last_layer[in] Influence areas of the current layer.
 * \param layer_idx[in] Number of the current layer.
 */
static void increase_areas_one_layer(
    const TreeModelVolumes              &volumes,
    const TreeSupportSettings           &config,
    // New areas at the layer below layer_idx
    std::vector<SupportElementMerging>  &merging_areas,
    // Layer above merging_areas.
    const LayerIndex                     layer_idx,
    // Layer elements above merging_areas.
    SupportElements                     &layer_elements,
    std::function<void()>                throw_on_cancel)
{
    using AvoidanceType = TreeModelVolumes::AvoidanceType;

    tbb::parallel_for(tbb::blocked_range<size_t>(0, merging_areas.size(), 1),
        [&](const tbb::blocked_range<size_t> &range) {
        for (size_t merging_area_idx = range.begin(); merging_area_idx < range.end(); ++ merging_area_idx) {
            SupportElementMerging   &merging_area   = merging_areas[merging_area_idx];
            assert(merging_area.parents.size() == 1);
            SupportElement          &parent         = layer_elements[merging_area.parents.front()];
            SupportElementState      elem           = SupportElementState::propagate_down(parent.state);
            const Polygons          &wall_restriction =
                // Abstract representation of the model outline. If an influence area would move through it, it could teleport through a wall.
                volumes.getWallRestriction(support_element_collision_radius(config, parent.state), layer_idx, parent.state.use_min_xy_dist);


            Polygons to_bp_data, to_model_data;
            coord_t radius = support_element_collision_radius(config, elem);

            // When the radius increases, the outer "support wall" of the branch will have been moved farther away from the center (as this is the definition of radius).
            // As it is not specified that the support_tree_angle has to be one of the center of the branch, it is here seen as the smaller angle of the outer wall of the branch, to the outer wall of the same branch one layer above.
            // As the branch may have become larger the distance between these 2 walls is smaller than the distance of the center points.
            // These extra distance is added to the movement distance possible for this layer.

            coord_t extra_speed = 5; // The extra speed is added to both movement distances. Also move 5 nanometres (coordinates are in nanometres) faster than allowed to avoid rounding errors.
            coord_t extra_slow_speed = 0; // Only added to the slow movement distance.
            const coord_t ceiled_parent_radius = volumes.ceilRadius(support_element_collision_radius(config, parent.state), parent.state.use_min_xy_dist);
            coord_t projected_radius_increased = config.getRadius(parent.state.effective_radius_height + 1, parent.state.elephant_foot_increases);
            coord_t projected_radius_delta = projected_radius_increased - support_element_collision_radius(config, parent.state);

            // When z distance is more than one layer up and down the Collision used to calculate the wall restriction will always include the wall (and not just the xy_min_distance) of the layer above and below like this (d = blocked area because of z distance):
            /*
             *  layer z+1:dddddiiiiiioooo
             *  layer z+0:xxxxxdddddddddd
             *  layer z-1:dddddxxxxxxxxxx
             *  For more detailed visualisation see calculateWallRestrictions
             */
            coord_t safe_movement_distance =
                (elem.use_min_xy_dist ? config.xy_min_distance : config.xy_distance) +
                (std::min(config.z_distance_top_layers, config.z_distance_bottom_layers) > 0 ? config.min_feature_size : 0);

            // safe_movement_distance is used as a divisor and as the safe_offset_inc() step,
            // so keep it non-zero to avoid division by zero and preserve branch movement.
            if (safe_movement_distance == 0)
                safe_movement_distance = scaled<coord_t>(0.1);

            if (ceiled_parent_radius == volumes.ceilRadius(projected_radius_increased, parent.state.use_min_xy_dist) ||
                projected_radius_increased < config.increase_radius_until_radius)
                // If it is guaranteed possible to increase the radius, the maximum movement speed can be increased, as it is assumed that the maximum movement speed is the one of the slower moving wall
                extra_speed += projected_radius_delta;
            else
                // if a guaranteed radius increase is not possible, only increase the slow speed
                // Ensure that the slow movement distance can not become larger than the fast one.
                extra_slow_speed += std::min(projected_radius_delta, (config.maximum_move_distance + extra_speed) - (config.maximum_move_distance_slow + extra_slow_speed));

            if (config.layer_start_bp_radius > layer_idx &&
                config.recommendedMinRadius(layer_idx - 1, elem.distance_to_top) < config.getRadius(elem.effective_radius_height + 1, elem.elephant_foot_increases)) {
                // Near the bed a tree leans faster, as in CuraEngine, but by no more than foot_move_increase(), the
                // room the step of the bodies leaves beyond the move of a branch. The slow move, though the move of a
                // branch bounds it already, gets no more than that either.
                if (ceiled_parent_radius == volumes.ceilRadius(config.getRadius(parent.state.effective_radius_height + 1, parent.state.elephant_foot_increases + 1), parent.state.use_min_xy_dist))
                    extra_speed += config.foot_move_increase();
                else
                    extra_slow_speed += std::min(config.foot_move_increase(),
                                                 config.maximum_move_distance - (config.maximum_move_distance_slow + extra_slow_speed));
            }

            const coord_t fast_speed = config.maximum_move_distance + extra_speed;
            const coord_t slow_speed = config.maximum_move_distance_slow + extra_speed + extra_slow_speed;

            Polygons offset_slow, offset_fast;

            bool add = false;
            bool bypass_merge = false;
            constexpr bool increase_radius = true, no_error = true, use_min_radius = true, move = true; // aliases for better readability

            // Determine in which order configurations are checked if they result in a valid influence area. Check will stop if a valid area is found
            std::vector<AreaIncreaseSettings> order;
            auto insertSetting = [&](AreaIncreaseSettings settings, bool back) {
                if (std::find(order.begin(), order.end(), settings) == order.end()) {
                    if (back)
                        order.emplace_back(settings);
                    else
                        order.insert(order.begin(), settings);
                }
            };

            // branch may still go though a hole, so a check has to be done whether the hole was already passed, and the regular avoidance can be used.
            if (!elem.can_use_safe_radius) {
                // if the radius until which it is always increased can not be guaranteed, move fast. This is to avoid holes smaller than the real branch radius.
                // This does not guarantee the avoidance of such holes, but ensures they are avoided if possible.
                // order.emplace_back(AvoidanceType::Slow,!increase_radius,no_error,!use_min_radius,move);
                insertSetting({ AvoidanceType::Slow, slow_speed, increase_radius, no_error, !use_min_radius, !move }, true); // did we go through the hole
                // in many cases the definition of hole is overly restrictive, so to avoid unnecessary fast movement in the tip, it is ignored there for a bit.
                // This CAN cause a branch to go though a hole it otherwise may have avoided.
                if (elem.distance_to_top < round_up_divide(config.tip_layers, size_t(2)))
                    insertSetting({ AvoidanceType::Fast, slow_speed, increase_radius, no_error, !use_min_radius, !move }, true);
                insertSetting({ AvoidanceType::FastSafe, fast_speed, increase_radius, no_error, !use_min_radius, !move }, true); // did we manage to avoid the hole
                insertSetting({ AvoidanceType::FastSafe, fast_speed, !increase_radius, no_error, !use_min_radius, move }, true);
                insertSetting({ AvoidanceType::Fast, fast_speed, !increase_radius, no_error, !use_min_radius, move }, true);
            } else {
                insertSetting({ AvoidanceType::Slow, slow_speed, increase_radius, no_error, !use_min_radius, move }, true);
                // while moving fast to be able to increase the radius (b) may seems preferable (over a) this can cause the a sudden skip in movement,
                // which looks similar to a layer shift and can reduce stability.
                // as such idx have chosen to only use the user setting for radius increases as a friendly recommendation.
                insertSetting({ AvoidanceType::Slow, slow_speed, !increase_radius, no_error, !use_min_radius, move }, true); // a
                if (elem.distance_to_top < config.tip_layers)
                    insertSetting({ AvoidanceType::FastSafe, slow_speed, increase_radius, no_error, !use_min_radius, move }, true);
                insertSetting({ AvoidanceType::FastSafe, fast_speed, increase_radius, no_error, !use_min_radius, move }, true); // b
                insertSetting({ AvoidanceType::FastSafe, fast_speed, !increase_radius, no_error, !use_min_radius, move }, true);
            }

            if (elem.use_min_xy_dist) {
                std::vector<AreaIncreaseSettings> new_order;
                // if the branch currently has to use min_xy_dist check if the configuration would also be valid
                // with the regular xy_distance before checking with use_min_radius (Only happens when Support Distance priority is z overrides xy )
                for (AreaIncreaseSettings settings : order) {
                    new_order.emplace_back(settings);
                    new_order.push_back({ settings.type, settings.increase_speed, settings.increase_radius, settings.no_error, use_min_radius, settings.move });
                }
                order = new_order;
            }
            if (elem.to_buildplate || (elem.to_model_gracious && intersection(parent.influence_area, volumes.getPlaceableAreas(radius, layer_idx, throw_on_cancel)).empty())) {
                // error case
                // it is normal that we wont be able to find a new area at some point in time if we wont be able to reach layer 0 aka have to connect with the model
                insertSetting({ AvoidanceType::Fast, fast_speed, !increase_radius, !no_error, elem.use_min_xy_dist, move }, true);
            }
            if (elem.distance_to_top < elem.dont_move_until && elem.can_use_safe_radius) // only do not move when holes would be avoided in every case.
                // Only do not move when already in a no hole avoidance with the regular xy distance.
                insertSetting({ AvoidanceType::Slow, 0, increase_radius, no_error, !use_min_radius, !move }, false);

            Polygons inc_wo_collision;
            // Check whether it is faster to calculate the area increased with the fast speed independently from the slow area, or time could be saved by reusing the slow area to calculate the fast one.
            // Calculated by comparing the steps saved when calcualting idependently with the saved steps when not.
            bool offset_independant_faster = radius / safe_movement_distance - int(config.maximum_move_distance + extra_speed < radius + safe_movement_distance) >
                                             round_up_divide((extra_speed + extra_slow_speed + config.maximum_move_distance_slow), safe_movement_distance);
            for (const AreaIncreaseSettings &settings : order) {
                if (settings.move) {
                    if (offset_slow.empty() && (settings.increase_speed == slow_speed || ! offset_independant_faster)) {
                        // offsetting in 2 steps makes our offsetted area rounder preventing (rounding) errors created by to pointy areas. At this point one can see that the Polygons class
                        // was never made for precision in the single digit micron range.
                        offset_slow = safe_offset_inc(parent.influence_area, extra_speed + extra_slow_speed + config.maximum_move_distance_slow,
                            wall_restriction, safe_movement_distance, offset_independant_faster ? safe_movement_distance + radius : 0, 2);
                    }
                    if (offset_fast.empty() && settings.increase_speed != slow_speed) {
                        if (offset_independant_faster)
                            offset_fast = safe_offset_inc(parent.influence_area, extra_speed + config.maximum_move_distance,
                                wall_restriction, safe_movement_distance, offset_independant_faster ? safe_movement_distance + radius : 0, 1);
                        else {
                            const coord_t delta_slow_fast = config.maximum_move_distance - (config.maximum_move_distance_slow + extra_slow_speed);
                            offset_fast = safe_offset_inc(offset_slow, delta_slow_fast, wall_restriction, safe_movement_distance, safe_movement_distance + radius, offset_independant_faster ? 2 : 1);
                        }
                    }
                }
                std::optional<SupportElementState> result;
                inc_wo_collision.clear();
                if (!settings.no_error) {
                    // ERROR CASE
                    // if the area becomes for whatever reason something that clipper sees as a line, offset would stop working, so ensure that even if it would be a line wrongly, it still actually has an area that can be increased
                    Polygons lines_offset = offset(to_polylines(parent.influence_area), scaled<float>(0.005), jtMiter, 1.2);
                    Polygons base_error_area = union_(parent.influence_area, lines_offset);
                    result = increase_single_area(volumes, config, settings, layer_idx, parent,
                        base_error_area, to_bp_data, to_model_data, inc_wo_collision, (config.maximum_move_distance + extra_speed) * 1.5);
#ifdef TREE_SUPPORT_SHOW_ERRORS
                    BOOST_LOG_TRIVIAL(error)
#else // TREE_SUPPORT_SHOW_ERRORS
                    BOOST_LOG_TRIVIAL(warning)
#endif // TREE_SUPPORT_SHOW_ERRORS
                          << "Influence area could not be increased! Data about the Influence area: "
                             "Radius: " << radius << " at layer: " << layer_idx - 1 << " NextTarget: " << elem.layer_idx << " Distance to top: " << elem.distance_to_top <<
                             " Elephant foot increases " << elem.elephant_foot_increases << " use_min_xy_dist " << elem.use_min_xy_dist << " to buildplate " << elem.to_buildplate <<
                             " gracious " << elem.to_model_gracious << " safe " << elem.can_use_safe_radius << " until move " << elem.dont_move_until << " \n "
                             "Parent " << &parent << ": Radius: " << support_element_collision_radius(config, parent.state) << " at layer: " << layer_idx << " NextTarget: " << parent.state.layer_idx <<
                             " Distance to top: " << parent.state.distance_to_top << " Elephant foot increases " << parent.state.elephant_foot_increases << "  use_min_xy_dist " << parent.state.use_min_xy_dist <<
                             " to buildplate " << parent.state.to_buildplate << " gracious " << parent.state.to_model_gracious << " safe " << parent.state.can_use_safe_radius << " until move " << parent.state.dont_move_until;
                    tree_supports_show_error("Potentially lost branch!"sv, true);
#ifdef TREE_SUPPORTS_TRACK_LOST
                    if (result)
                        result->lost = true;
#endif // TREE_SUPPORTS_TRACK_LOST
                } else
                    result = increase_single_area(volumes, config, settings, layer_idx, parent,
                        settings.increase_speed == slow_speed ? offset_slow : offset_fast, to_bp_data, to_model_data, inc_wo_collision, 0);

                if (result) {
                    elem = *result;
                    radius = support_element_collision_radius(config, elem);
                    add = true;
                    // do not merge if the branch should not move or the priority has to be to get farther away from the model.
                    bypass_merge = !settings.move || (settings.use_min_distance && elem.distance_to_top < config.tip_layers);
                    if (settings.move)
                        elem.dont_move_until = 0;
                    else
                        elem.result_on_layer = parent.state.result_on_layer;

                    elem.can_use_safe_radius = settings.type != AvoidanceType::Fast;

                    if (!settings.use_min_distance)
                        elem.use_min_xy_dist = false;
                    if (!settings.no_error)
#ifdef TREE_SUPPORT_SHOW_ERRORS
                        BOOST_LOG_TRIVIAL(error)
#else // TREE_SUPPORT_SHOW_ERRORS
                        BOOST_LOG_TRIVIAL(info)
#endif // TREE_SUPPORT_SHOW_ERRORS
                            << "Trying to keep area by moving faster than intended: Success";
                    break;
                } else if (!settings.no_error)
                    BOOST_LOG_TRIVIAL(warning) << "Trying to keep area by moving faster than intended: FAILURE! WRONG BRANCHES LIKLY!";
            }

            if (add) {
                // Union seems useless, but some rounding errors somewhere can cause to_bp_data to be slightly bigger than it should be.
                assert(! inc_wo_collision.empty() || ! to_bp_data.empty() || ! to_model_data.empty());
                Polygons max_influence_area = safe_union(
                    diff_clipped(inc_wo_collision, volumes.getCollision(radius, layer_idx - 1, elem.use_min_xy_dist)),
                    safe_union(to_bp_data, to_model_data));
                merging_area.state = elem;
                assert(!max_influence_area.empty());
                merging_area.set_bbox(get_extents(max_influence_area));
                merging_area.areas.influence_areas = std::move(max_influence_area);
                if (! bypass_merge) {
                    if (elem.to_buildplate)
                        merging_area.areas.to_bp_areas = std::move(to_bp_data);
                    if (config.support_rests_on_model)
                        merging_area.areas.to_model_areas = std::move(to_model_data);
                }
            } else {
                // If the bottom most point of a branch is set, later functions will assume that the position is valid, and ignore it.
                // But as branches connecting with the model that are to small have to be culled, the bottom most point has to be not set.
                // A point can be set on the top most tip layer (maybe more if it should not move for a few layers).
                parent.state.result_on_layer_reset();
                parent.state.to_model_gracious = false;
#ifdef TREE_SUPPORTS_TRACK_LOST
                parent.state.verylost = true;
#endif // TREE_SUPPORTS_TRACK_LOST
            }

            throw_on_cancel();
        }
    }, tbb::simple_partitioner());
}

[[nodiscard]] static SupportElementState merge_support_element_states(
    const SupportElementState &first, const SupportElementState &second, const Point &next_position, const coord_t layer_idx,
    const TreeSupportSettings &config)
{
    SupportElementState out;
    out.next_position   = next_position;
    out.layer_idx       = layer_idx;
    out.use_min_xy_dist = first.use_min_xy_dist || second.use_min_xy_dist;
    out.supports_roof   = first.supports_roof || second.supports_roof;
    out.dont_move_until = std::max(first.dont_move_until, second.dont_move_until);
    out.can_use_safe_radius = first.can_use_safe_radius || second.can_use_safe_radius;
    // Preserve the deepest outstanding roof recovery request across merged sub-branches.
    out.set_pending_roof_recovery(
        std::max(first.missing_roof_layers, second.missing_roof_layers),
        std::max(first.roof_recovery_dtt, second.roof_recovery_dtt));
    out.skip_ovalisation = false;
    if (first.target_height > second.target_height) {
        out.target_height   = first.target_height;
        out.target_position = first.target_position;
    } else {
        out.target_height   = second.target_height;
        out.target_position = second.target_position;
    }
    out.effective_radius_height = std::max(first.effective_radius_height, second.effective_radius_height);
    out.distance_to_top = std::max(first.distance_to_top, second.distance_to_top);

    out.to_buildplate = first.to_buildplate && second.to_buildplate;
    out.to_model_gracious = first.to_model_gracious && second.to_model_gracious; // valid as we do not merge non-gracious with gracious

    out.elephant_foot_increases = 0;
    if (config.bp_radius_increase_per_layer > config.branch_radius_increase_per_layer) {
        coord_t foot_increase_radius = std::abs(std::max(support_element_collision_radius(config, second), support_element_collision_radius(config, first)) - support_element_collision_radius(config, out));
        // elephant_foot_increases has to be recalculated, as when a smaller tree with a larger elephant_foot_increases merge with a larger branch
        // the elephant_foot_increases may have to be lower as otherwise the radius suddenly increases. This results often in a non integer value.
        out.elephant_foot_increases = foot_increase_radius / (config.bp_radius_increase_per_layer - config.branch_radius_increase_per_layer);
    }

    return out;
}

bool merge_influence_areas_two_elements(
    const TreeModelVolumes &volumes, const TreeSupportSettings &config, const LayerIndex layer_idx,
    SupportElementMerging &dst, SupportElementMerging &src)
{
    // Don't merge gracious with a non gracious area as bad placement could negatively impact reliability of the whole subtree.
    const bool merging_gracious_and_non_gracious = dst.state.to_model_gracious != src.state.to_model_gracious;
    // Could cause some issues with the increase of one area, as it is assumed that if the smaller is increased
    // by the delta to the larger it is engulfed by it already. But because a different collision
    // may be removed from the in draw_area() generated circles, this assumption could be wrong.
    const bool merging_min_and_regular_xy        = dst.state.use_min_xy_dist != src.state.use_min_xy_dist;

    if (merging_gracious_and_non_gracious || merging_min_and_regular_xy)
        return false;

    const BranchMergeReach merge_reach = branch_merge_reach(config, dst.state, src.state);
    const SupportElementMerging &smaller_rad = merge_reach.first_moves ? dst : src;
    const SupportElementMerging &bigger_rad  = merge_reach.first_moves ? src : dst;
    const coord_t real_radius_delta = merge_reach.distance;
    {
        // Testing intersection of bounding boxes.
        // Expand the smaller radius branch bounding box to match the lambda intersect_small_with_bigger() below.
        // Because the lambda intersect_small_with_bigger() applies a rounded offset, a snug offset of the bounding box
        // is sufficient. On the other side, if a mitered offset was used by the lambda,
        // the bounding box expansion would have to account for the mitered extension of the sharp corners.
        Eigen::AlignedBox<coord_t, 2> smaller_bbox = smaller_rad.bbox();
        smaller_bbox.min() -= Point{ real_radius_delta, real_radius_delta };
        smaller_bbox.max() += Point{ real_radius_delta, real_radius_delta };
        if (! smaller_bbox.intersects(bigger_rad.bbox()))
            return false;
    }

    // Accumulator of a radius increase of a "to model" branch by merging in a "to build plate" branch.
    coord_t increased_to_model_radius = 0;
    const bool merging_to_bp                     = dst.state.to_buildplate && src.state.to_buildplate;
    if (! merging_to_bp) {
        // Get the real radius increase as the user does not care for the collision model.
        if (dst.state.to_buildplate != src.state.to_buildplate) {
            // Merging a "to build plate" branch with a "to model" branch.
            // Don't allow merging a thick "to build plate" branch into a thinner "to model" branch.
            const coord_t rdst = support_element_radius(config, dst.state);
            const coord_t rsrc = support_element_radius(config, src.state);
            if (dst.state.to_buildplate) {
                if (rsrc < rdst)
                    increased_to_model_radius = src.state.increased_to_model_radius + rdst - rsrc;
            } else {
                if (rsrc > rdst)
                    increased_to_model_radius = dst.state.increased_to_model_radius + rsrc - rdst;
            }
            if (increased_to_model_radius > config.max_to_model_radius_increase)
                return false;
        }
        // if a merge could place a stable branch on unstable ground, would be increasing the radius further
        // than allowed to when merging to model and to_bp trees or would merge to model before it is known
        // they will even been drawn the merge is skipped
        if (! dst.state.supports_roof && ! src.state.supports_roof &&
            std::max(src.state.distance_to_top, dst.state.distance_to_top) < config.min_dtt_to_model)
            return false;
    }

    // Area of the bigger radius is used to ensure correct placement regarding the relevant avoidance,
    // so if that would change an invalid area may be created.
    if (! bigger_rad.state.can_use_safe_radius && smaller_rad.state.can_use_safe_radius)
        return false;

    // the bigger radius is used to verify that the area is still valid after the increase with the delta.
    // If there were a point where the big influence area could be valid with can_use_safe_radius
    // the element would already be can_use_safe_radius.
    // the smaller radius, which gets increased by delta may reach into the area where use_min_xy_dist is no longer required.
    const bool use_min_radius = bigger_rad.state.use_min_xy_dist && smaller_rad.state.use_min_xy_dist;

    // The idea is that the influence area with the smaller collision radius is increased by the radius difference.
    // If this area has any intersections with the influence area of the larger collision radius, a branch (of the larger collision radius) placed in this intersection, has already engulfed the branch of the smaller collision radius.
    // Because of this a merge may happen even if the influence areas (that represent possible center points of branches) do not intersect yet.
    // This holds only for a smaller branch no thicker than the larger one, see branch_merge_reach().
    const coord_t   smaller_collision_radius    = support_element_collision_radius(config, smaller_rad.state);
    const Polygons &collision                   = volumes.getCollision(smaller_collision_radius, layer_idx - 1, use_min_radius);
    auto            intersect_small_with_bigger = [real_radius_delta, smaller_collision_radius, &collision, &config](const Polygons &small, const Polygons &bigger) {
        return intersection(
            safe_offset_inc(
                small, real_radius_delta, collision,
                // -3 avoids possible rounding errors
                2 * (config.xy_distance + smaller_collision_radius - 3), 0, 0),
            bigger);
    };
//#define TREES_MERGE_RATHER_LATER
    Polygons intersect = 
#ifdef TREES_MERGE_RATHER_LATER
        intersection(
#else
        intersect_small_with_bigger(            
#endif
        merging_to_bp ? smaller_rad.areas.to_bp_areas : smaller_rad.areas.to_model_areas,
        merging_to_bp ? bigger_rad.areas.to_bp_areas : bigger_rad.areas.to_model_areas);

    const auto _tiny_area_threshold = tiny_area_threshold();
    // dont use empty as a line is not empty, but for this use-case it very well may be (and would be one layer down as union does not keep lines)
    // check if the overlap is large enough (Small ares tend to attract rounding errors in clipper).
    if (area(intersect) <= _tiny_area_threshold)
        return false;

    // While 0.025 was guessed as enough, i did not have reason to change it.
    if (area(offset(intersect, scaled<float>(-0.025), jtMiter, 1.2)) <= _tiny_area_threshold)
        return false;

#ifdef TREES_MERGE_RATHER_LATER
    intersect = 
        intersect_small_with_bigger(
            merging_to_bp ? smaller_rad.areas.to_bp_areas : smaller_rad.areas.to_model_areas,
            merging_to_bp ? bigger_rad.areas.to_bp_areas : bigger_rad.areas.to_model_areas);
#endif

    // Do the actual merge now that the branches are confirmed to be able to intersect.
    // calculate which point is closest to the point of the last merge (or tip center if no merge above it has happened)
    // used at the end to estimate where to best place the branch on the bottom most layer
    // could be replaced with a random point inside the new area
    Point new_pos = move_inside_if_outside(intersect, dst.state.next_position);

    SupportElementState new_state = merge_support_element_states(dst.state, src.state, new_pos, layer_idx - 1, config);
    new_state.increased_to_model_radius = increased_to_model_radius == 0 ?
        // increased_to_model_radius was not set yet. Propagate maximum.
        std::max(dst.state.increased_to_model_radius, src.state.increased_to_model_radius) :
        increased_to_model_radius;

    // Rather unioning with "intersect" due to some rounding errors.
    Polygons influence_areas = safe_union(
        intersect_small_with_bigger(smaller_rad.areas.influence_areas, bigger_rad.areas.influence_areas),
        intersect);

    Polygons to_model_areas;
    if (merging_to_bp && config.support_rests_on_model)
        to_model_areas = new_state.to_model_gracious ?
            // Rather unioning with "intersect" due to some rounding errors.
            safe_union(
                intersect_small_with_bigger(smaller_rad.areas.to_model_areas, bigger_rad.areas.to_model_areas),
                intersect) :
            influence_areas;

    dst.parents.insert(dst.parents.end(), src.parents.begin(), src.parents.end());
    dst.state = new_state;
    dst.areas.influence_areas = std::move(influence_areas);
    dst.areas.to_bp_areas.clear();
    dst.areas.to_model_areas.clear();
    if (merging_to_bp) {
        dst.areas.to_bp_areas = std::move(intersect);
        if (config.support_rests_on_model)
            dst.areas.to_model_areas = std::move(to_model_areas);
    } else
        dst.areas.to_model_areas = std::move(intersect);
    // Update the bounding box.
    BoundingBox bbox(get_extents(dst.areas.influence_areas));
    bbox.merge(get_extents(dst.areas.to_bp_areas));
    bbox.merge(get_extents(dst.areas.to_model_areas));
    dst.set_bbox(bbox);
    // Clear the source data.
    src.areas.clear();
    src.parents.clear();
    return true;
}

/*!
 * \brief Merges Influence Areas if possible.
 *
 * Branches which do overlap have to be merged. This helper merges all elements in input with the elements into reduced_new_layer.
 * Elements in input_aabb are merged together if possible, while elements reduced_new_layer_aabb are not checked against each other.
 *
 * \param reduced_aabb[in,out] The already processed elements.
 * \param input_aabb[in] Not yet processed elements
 * \param to_bp_areas[in] The Elements of the current Layer that will reach the buildplate. Value is the influence area where the center of a circle of support may be placed.
 * \param to_model_areas[in] The Elements of the current Layer that do not have to reach the buildplate. Also contains main as every element that can reach the buildplate is not forced to.
 * Value is the influence area where the center of a circle of support may be placed.
 * \param influence_areas[in] The influence areas without avoidance removed.
 * \param insert_bp_areas[out] Elements to be inserted into the main dictionary after the Helper terminates.
 * \param insert_model_areas[out] Elements to be inserted into the secondary dictionary after the Helper terminates.
 * \param insert_influence[out] Elements to be inserted into the dictionary containing the largest possibly valid influence area (ignoring if the area may not be there because of avoidance)
 * \param erase[out] Elements that should be deleted from the above dictionaries.
 * \param layer_idx[in] The Index of the current Layer.
 */

static SupportElementMerging* merge_influence_areas_leaves(
    const TreeModelVolumes &volumes, const TreeSupportSettings &config, const LayerIndex layer_idx,
    SupportElementMerging * const dst_begin, SupportElementMerging *dst_end)
{
    // Merging at the lowest level of the AABB tree. Checking one against each other, O(n^2).
    assert(dst_begin < dst_end);
    for (SupportElementMerging *i = dst_begin; i + 1 < dst_end;) {
        for (SupportElementMerging *j = i + 1; j != dst_end;)
            if (merge_influence_areas_two_elements(volumes, config, layer_idx, *i, *j)) {
                // i was merged with j, j is empty.
                if (j != -- dst_end)
                    *j = std::move(*dst_end);
                goto merged;
            } else
                ++ j;
        // not merged
        ++ i;
    merged:
        ;
    }
    return dst_end;
}

static SupportElementMerging* merge_influence_areas_two_sets(
    const TreeModelVolumes &volumes, const TreeSupportSettings &config, const LayerIndex layer_idx,
    SupportElementMerging * const dst_begin, SupportElementMerging *       dst_end,
    SupportElementMerging *       src_begin, SupportElementMerging * const src_end)
{
    // Merging src into dst.
    // Areas of src should not overlap with areas of another elements of src.
    // Areas of dst should not overlap with areas of another elements of dst.
    // The memory from dst_begin to src_end is reserved for the merging operation,
    // src follows dst.
    assert(src_begin < src_end);
    assert(dst_begin < dst_end);
    assert(dst_end <= src_begin);
    // A branch moves by the difference of two radii at most to merge, see branch_merge_reach(): those whose boxes lie
    // farther apart than the largest radius do not merge. Of the pairs of a wide support nearly all are such, and
    // finding the radii of each took most of the time.
    coord_t    widest   = 0;
    const auto widen_to = [&widest, &config](const SupportElementMerging &elem) {
        widest = std::max(widest, support_element_radius(config, elem.state));
    };
    std::for_each(dst_begin, dst_end, widen_to);
    std::for_each(src_begin, src_end, widen_to);
    const auto within_reach = [&widest](const SupportElementMerging &first, const SupportElementMerging &second) {
        Eigen::AlignedBox<coord_t, 2> box = first.bbox();
        box.min() -= Point{ widest, widest };
        box.max() += Point{ widest, widest };
        return box.intersects(second.bbox());
    };
    for (SupportElementMerging *src = src_begin; src != src_end; ++ src) {
        SupportElementMerging         *dst      = dst_begin;
        SupportElementMerging         *merged   = nullptr;
        for (; dst != dst_end; ++ dst)
            if (within_reach(*dst, *src) &&
                merge_influence_areas_two_elements(volumes, config, layer_idx, *dst, *src)) {
                merged = dst ++;
                widen_to(*merged);
                if (src != src_begin)
                    // Compactify src.
                    *src = std::move(*src_begin);
                ++ src_begin;
                break;
            }
        for (; dst != dst_end;)
            if (within_reach(*merged, *dst) &&
                merge_influence_areas_two_elements(volumes, config, layer_idx, *merged, *dst)) {
                widen_to(*merged);
                // Compactify dst.
                if (dst != -- dst_end)
                    *dst = std::move(*dst_end);
            } else
                ++ dst;
    }
    // Compactify src elements that were not merged with dst to the end of dst.
    assert(dst_end <= src_begin);
    if (dst_end == src_begin)
        dst_end = src_end;
    else
        while (src_begin != src_end)
            *dst_end ++ = std::move(*src_begin ++);

    return dst_end;
}

/*!
 * \brief Merges Influence Areas at one layer if possible.
 *
 * Branches which do overlap have to be merged. This manages the helper and uses a divide and conquer approach to parallelize this problem. This parallelization can at most accelerate the merging by a factor of 2.
 *
 * \param to_bp_areas[in] The Elements of the current Layer that will reach the buildplate.
 *  Value is the influence area where the center of a circle of support may be placed.
 * \param to_model_areas[in] The Elements of the current Layer that do not have to reach the buildplate. Also contains main as every element that can reach the buildplate is not forced to.
 *  Value is the influence area where the center of a circle of support may be placed.
 * \param influence_areas[in] The Elements of the current Layer without avoidances removed. This is the largest possible influence area for this layer.
 *  Value is the influence area where the center of a circle of support may be placed.
 * \param layer_idx[in] The current layer.
 */
void merge_influence_areas(
    const TreeModelVolumes             &volumes,
    const TreeSupportSettings          &config,
    const LayerIndex                    layer_idx,
    std::vector<SupportElementMerging> &influence_areas,
    std::function<void()>               throw_on_cancel)
{
    const size_t input_size = influence_areas.size();
    if (input_size == 0)
        return;

    // Merging by divide & conquer.
    // The majority of time is consumed by Clipper polygon operations, intersection is accelerated by bounding boxes.
    // Sorting input into an AABB tree helps to perform most of the intersections at first iterations,
    // thus reducing computation when merging larger subtrees.
    // The actual merge logic is found in merge_influence_areas_two_sets.

    // Build an AABB tree over the influence areas.
    //FIXME A full tree does not need to be built, the lowest level branches will be always bucketed.
    // However the additional time consumed is negligible.
    AABBTreeIndirect::Tree<2, coord_t> tree;
    // Sort influence_areas in place.
    tree.build_modify_input(influence_areas);

    throw_on_cancel();

    // Prepare the initial buckets as ranges of influence areas. The initial buckets contain power of 2 influence areas to follow
    // the branching of the AABB tree.
    // Vectors of ranges of influence areas, following the branching of the AABB tree:
    std::vector<std::pair<SupportElementMerging*, SupportElementMerging*>> buckets;
    // Initial number of buckets for 1st round of merging.
    size_t num_buckets_initial;
    {
        // How many buckets per first merge iteration?
        // Fixed at 4: merging is not associative, so sizing buckets off max_concurrency() made
        // results depend on the core count of the slicing machine.
        const size_t bucket_size     = 4;
        num_buckets_initial          = (input_size + 2) / 4;
        // Fill in the buckets.
        SupportElementMerging *it = influence_areas.data();
        // Reserve one more bucket to keep a single influence area which will not be merged in the first iteration.
        buckets.reserve(num_buckets_initial + 1);
        for (size_t i = 0; i < num_buckets_initial; ++ i, it += bucket_size)
            buckets.emplace_back(std::make_pair(it, it + bucket_size));
        SupportElementMerging *it_end = influence_areas.data() + influence_areas.size();
        if (buckets.back().second >= it_end) {
            // Last bucket is less than size 4, but bigger than size 1.
            buckets.back().second = std::min(buckets.back().second, it_end);
        } else {
            // Last bucket is size 1, it will not be merged in the first iteration.
            assert(it + 1 == it_end);
            buckets.emplace_back(std::make_pair(it, it_end));
        }
    }

    // 1st merge iteration, merge one with each other.
    tbb::parallel_for(tbb::blocked_range<size_t>(0, num_buckets_initial),
        [&](const tbb::blocked_range<size_t> &range) {
        for (size_t idx = range.begin(); idx < range.end(); ++ idx) {
            // Merge bucket_count adjacent to each other, merging uneven bucket numbers into even buckets
            buckets[idx].second = merge_influence_areas_leaves(volumes, config, layer_idx, buckets[idx].first, buckets[idx].second);
            throw_on_cancel();
        }
    });

    // Further merge iterations, merging one AABB subtree with another one, hopefully minimizing intersections between the elements
    // of each of the subtree.
    while (buckets.size() > 1) {
        tbb::parallel_for(tbb::blocked_range<size_t>(0, buckets.size() / 2),
            [&](const tbb::blocked_range<size_t> &range) {
            for (size_t idx = range.begin(); idx < range.end(); ++ idx) {
                const size_t bucket_pair_idx = idx * 2;
                // Merge bucket_count adjacent to each other, merging uneven bucket numbers into even buckets
                buckets[bucket_pair_idx].second = merge_influence_areas_two_sets(volumes, config, layer_idx,
                    buckets[bucket_pair_idx].first, buckets[bucket_pair_idx].second,
                    buckets[bucket_pair_idx + 1].first, buckets[bucket_pair_idx + 1].second);
                throw_on_cancel();
            }
        });
        // Remove odd buckets, which were merged into even buckets.
        size_t new_size = (buckets.size() + 1) / 2;
        for (size_t i = 1; i < new_size; ++ i)
            buckets[i] = std::move(buckets[i * 2]);
        buckets.erase(buckets.begin() + new_size, buckets.end());
    }
}

/*!
 * \brief Propagates influence downwards, and merges overlapping ones.
 *
 * \param move_bounds[in,out] All currently existing influence areas
 */
static void create_layer_pathing(const TreeModelVolumes &volumes, const TreeSupportSettings &config, std::vector<SupportElements> &move_bounds, std::function<void()> throw_on_cancel)
{
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
    const double data_size_inverse = 1 / double(move_bounds.size());
    double progress_total = TREE_PROGRESS_PRECALC_AVO + TREE_PROGRESS_PRECALC_COLL + TREE_PROGRESS_GENERATE_NODES;
#endif // SLIC3R_TREESUPPORTS_PROGRESS

    auto dur_inc   = std::chrono::duration_values<std::chrono::nanoseconds>::zero();
    auto dur_total = std::chrono::duration_values<std::chrono::nanoseconds>::zero();

    const auto _tiny_area_threshold = tiny_area_threshold();

    // Calculate the influence areas for each layer below (Top down)
    // This is done by first increasing the influence area by the allowed movement distance, and merging them with other influence areas if possible
    for (int layer_idx = int(move_bounds.size()) - 1; layer_idx > 0; -- layer_idx)
        if (SupportElements &prev_layer = move_bounds[layer_idx]; ! prev_layer.empty()) {
            const auto ta               = std::chrono::high_resolution_clock::now();

            // ### Increase the influence areas by the allowed movement distance
            std::vector<SupportElementMerging> influence_areas;
            influence_areas.reserve(prev_layer.size());
            for (int32_t element_idx = 0; element_idx < int32_t(prev_layer.size()); ++ element_idx) {
                SupportElement &el = prev_layer[element_idx];
                assert(!el.influence_area.empty());
                SupportElement::ParentIndices parents;
                parents.emplace_back(element_idx);
                influence_areas.push_back({ el.state, parents });
            }
            increase_areas_one_layer(volumes, config, influence_areas, layer_idx, prev_layer, throw_on_cancel);

            // Place already fully constructed elements to the output, remove them from influence_areas.
            SupportElements &this_layer = move_bounds[layer_idx - 1];
            influence_areas.erase(std::remove_if(influence_areas.begin(), influence_areas.end(),
                [&this_layer, &_tiny_area_threshold, layer_idx](SupportElementMerging &elem) {
                    if (elem.areas.influence_areas.empty())
                        // This area was removed completely due to collisions.
                        return true;
                    if (elem.areas.to_bp_areas.empty() && elem.areas.to_model_areas.empty()) {
                        if (area(elem.areas.influence_areas) < _tiny_area_threshold) {
                            BOOST_LOG_TRIVIAL(warning) << "Insert Error of Influence area bypass on layer " << layer_idx - 1;
                            tree_supports_show_error("Insert error of area after bypassing merge.\n"sv, true);
                        }
                        // Move the area to output.
                        this_layer.emplace_back(elem.state, std::move(elem.parents), std::move(elem.areas.influence_areas));
                        return true;
                    }
                    // Keep the area.
                    return false;
                }),
                influence_areas.end());

            dur_inc += std::chrono::high_resolution_clock::now() - ta;
            // ### Calculate which influence areas overlap, and merge them into a new influence area (simplified: an intersection of influence areas that have such an intersection)
            if (influence_areas.size() > 1)
                merge_influence_areas(volumes, config, layer_idx, influence_areas, throw_on_cancel);

            dur_total += std::chrono::high_resolution_clock::now() - ta;

            // Save calculated elements to output, and allocate Polygons on heap, as they will not be changed again.
            std::vector<Polygons> new_areas(influence_areas.size());
            tbb::parallel_for(tbb::blocked_range<size_t>(0, influence_areas.size()),
                [&](const tbb::blocked_range<size_t> &range) {
                    throw_on_cancel();
                    for (size_t i = range.begin(); i < range.end(); ++ i)
                        if (! influence_areas[i].areas.influence_areas.empty())
                            new_areas[i] = safe_union(influence_areas[i].areas.influence_areas);
                });
            for (size_t i = 0; i < influence_areas.size(); ++ i)
                if (SupportElementMerging &elem = influence_areas[i]; ! elem.areas.influence_areas.empty()) {
                    Polygons &new_area = new_areas[i];
                    // The loop above is skipped where a loop in parallel around all this is stopped.
                    if (new_area.empty())
                        new_area = safe_union(elem.areas.influence_areas);
                    if (area(new_area) < _tiny_area_threshold) {
                        BOOST_LOG_TRIVIAL(warning) << "Insert Error of Influence area on layer " << layer_idx - 1 << ". Origin of " << elem.parents.size() << " areas. Was to bp " << elem.state.to_buildplate;
                        tree_supports_show_error("Insert error of area after merge.\n"sv, true);
                    }
                    this_layer.emplace_back(elem.state, std::move(elem.parents), std::move(new_area));
                }

    #ifdef SLIC3R_TREESUPPORTS_PROGRESS
            progress_total += data_size_inverse * TREE_PROGRESS_AREA_CALC;
            Progress::messageProgress(Progress::Stage::SUPPORT, progress_total * m_progress_multiplier + m_progress_offset, TREE_PROGRESS_TOTAL);
    #endif
            throw_on_cancel();
        }

    BOOST_LOG_TRIVIAL(info) << "Time spent with creating influence areas' subtasks: Increasing areas " << dur_inc.count() / 1000000 <<
        " ms merging areas: " << (dur_total - dur_inc).count() / 1000000 << " ms";
}

/*!
 * \brief Sets the result_on_layer for all parents based on the SupportElement supplied.
 *
 * \param elem[in] The SupportElements, which parent's position should be determined.
 */
static void set_points_on_areas(const SupportElement &elem, SupportElements *layer_above)
{
    assert(!elem.state.deleted);
    assert(layer_above != nullptr || elem.parents.empty());

    // Based on the branch center point of the current layer, the point on the next (further up) layer is calculated.
    if (! elem.state.result_on_layer_is_set()) {
        BOOST_LOG_TRIVIAL(warning) << "Uninitialized support element";
        tree_supports_show_error("Uninitialized support element. A branch may be missing.\n"sv, true);
        return;
    }

    if (layer_above)
        for (int32_t next_elem_idx : elem.parents) {
            assert(next_elem_idx >= 0);
            SupportElement &next_elem = (*layer_above)[next_elem_idx];
            assert(! next_elem.state.deleted);
            // if the value was set somewhere else it it kept. This happens when a branch tries not to move after being unable to create a roof.
            if (! next_elem.state.result_on_layer_is_set()) {
                // Move inside has edgecases (see tests) so DONT use Polygons.inside to confirm correct move, Error with distance 0 is <= 1
                // it is not required to check if how far this move moved a point as is can be larger than maximum_movement_distance.
                // While this seems like a problem it may for example occur after merges.
                next_elem.state.result_on_layer = move_inside_if_outside(next_elem.influence_area, elem.state.result_on_layer);
                // do not call recursive because then amount of layers would be restricted by the stack size
            }
            // Mark the parent element as accessed from a valid child element.
            next_elem.state.marked = true;
        }
}

static void set_to_model_contact_simple(SupportElement &elem)
{
    const Point best = move_inside_if_outside(elem.influence_area, elem.state.next_position);
    elem.state.result_on_layer = best;
    BOOST_LOG_TRIVIAL(debug) << "Added NON gracious Support On Model Point (" << best.x() << "," << best.y() << "). The current layer is " << elem.state.layer_idx;
}

/*!
 * \brief Get the best point to connect to the model and set the result_on_layer of the relevant SupportElement accordingly.
 *
 * \param move_bounds[in,out] All currently existing influence areas
 * \param first_elem[in,out] SupportElement that did not have its result_on_layer set meaning that it does not have a child element.
 * \param layer_idx[in] The current layer.
 */
static void set_to_model_contact_to_model_gracious(
    const TreeModelVolumes          &volumes,
    const TreeSupportSettings       &config,
    std::vector<SupportElements>    &move_bounds,
    SupportElement                  &first_elem,
    std::function<void()>            throw_on_cancel)
{
    SupportElement *last_successfull_layer = nullptr;

    // check for every layer upwards, up to the point where this influence area was created (either by initial insert or merge) if the branch could be placed on it, and highest up layer index.
    {
        SupportElement *elem = &first_elem;
        for (LayerIndex layer_check = elem->state.layer_idx;
            ! intersection(elem->influence_area, volumes.getPlaceableAreas(support_element_collision_radius(config, elem->state), layer_check, throw_on_cancel)).empty();
            elem = &move_bounds[++ layer_check][elem->parents.front()]) {
            assert(elem->state.layer_idx == layer_check);
            assert(! elem->state.deleted);
            assert(elem->state.to_model_gracious);
            last_successfull_layer = elem;
            if (elem->parents.size() != 1)
                // Reached merge point.
                break;
        }
    }

    // Could not find valid placement, even though it should exist => error handling
    if (last_successfull_layer == nullptr) {
        BOOST_LOG_TRIVIAL(warning) << "No valid placement found for to model gracious element on layer " << first_elem.state.layer_idx;
        tree_supports_show_error("Could not fine valid placement on model! Just placing it down anyway. Could cause floating branches."sv, true);
        first_elem.state.to_model_gracious = false;
        set_to_model_contact_simple(first_elem);
    } else {
        // Found a gracious area above first_elem. Remove all below last_successfull_layer.
        {
            LayerIndex parent_layer_idx = first_elem.state.layer_idx;
            for (SupportElement *elem = &first_elem; elem != last_successfull_layer; elem = &move_bounds[++ parent_layer_idx][elem->parents.front()]) {
                assert(! elem->state.deleted);
                elem->state.deleted = true;
            }
        }
        // Guess a point inside the influence area, in which the branch will be placed in.
        const Point best = move_inside_if_outside(last_successfull_layer->influence_area, last_successfull_layer->state.next_position);
        last_successfull_layer->state.result_on_layer = best;
        BOOST_LOG_TRIVIAL(debug) << "Added gracious Support On Model Point (" << best.x() << "," << best.y() << "). The current layer is " << last_successfull_layer;
    }
}

// Remove elements marked as "deleted", update indices to parents.
static void remove_deleted_elements(std::vector<SupportElements> &move_bounds)
{
    std::vector<int32_t> map_parents;
    std::vector<int32_t> map_current;
    for (LayerIndex layer_idx = LayerIndex(move_bounds.size()) - 1; layer_idx >= 0; -- layer_idx) {
        SupportElements &layer = move_bounds[layer_idx];
        map_current.clear();
        for (int32_t i = 0; i < int32_t(layer.size());) {
            SupportElement &element = layer[i];
            if (element.state.deleted) {
                if (map_current.empty()) {
                    // Initialize with identity map.
                    map_current.assign(layer.size(), 0);
                    std::iota(map_current.begin(), map_current.end(), 0);
                }
                // Delete all "deleted" elements from the end of the layer vector.
                while (i < int32_t(layer.size()) && layer.back().state.deleted) {
                    layer.pop_back();
                    // Mark as deleted in the map.
                    map_current[layer.size()] = -1;
                }
                assert(i == layer.size() || i + 1 < layer.size());
                if (i + 1 < int32_t(layer.size())) {
                    element = std::move(layer.back());
                    layer.pop_back();
                    // Mark the current element as deleted.
                    map_current[i] = -1;
                    // Mark the moved element as moved to index i.
                    map_current[layer.size()] = i;
                }
            } else {
                // Current element is not deleted. Update its parent indices.
                if (! map_parents.empty())
                    for (int32_t &parent_idx : element.parents)
                        parent_idx = map_parents[parent_idx];
                ++ i;
            }
        }
        std::swap(map_current, map_parents);
    }
}

/*!
 * \brief Set the result_on_layer point for all influence areas
 *
 * \param move_bounds[in,out] All currently existing influence areas
 */
static void create_nodes_from_area(
    const TreeModelVolumes       &volumes,
    const TreeSupportSettings    &config,
    std::vector<SupportElements> &move_bounds,
    std::function<void()>         throw_on_cancel)
{
    // Initialize points on layer 0, with a "random" point in the influence area.
    // Point is chosen based on an inaccurate estimate where the branches will split into two, but every point inside the influence area would produce a valid result.
    {
        SupportElements *layer_above = move_bounds.size() > 1 ? &move_bounds[1] : nullptr;
        if (layer_above) {
            for (SupportElement &elem : *layer_above)
                elem.state.marked = false;
        }
        for (SupportElement &init : move_bounds.front()) {
            init.state.result_on_layer = move_inside_if_outside(init.influence_area, init.state.next_position);
            // Also set the parent nodes, as these will be required for the first iteration of the loop below and mark the parent nodes.
            set_points_on_areas(init, layer_above);
        }
    }

    throw_on_cancel();

    for (LayerIndex layer_idx = 1; layer_idx < LayerIndex(move_bounds.size()); ++ layer_idx) {
        auto &layer       = move_bounds[layer_idx];
        auto *layer_above = layer_idx + 1 < LayerIndex(move_bounds.size()) ? &move_bounds[layer_idx + 1] : nullptr;
        if (layer_above)
            for (SupportElement &elem : *layer_above)
                elem.state.marked = false;
        for (SupportElement &elem : layer) {
            assert(! elem.state.deleted);
            assert(elem.state.layer_idx == layer_idx);
            // check if the resulting center point is not yet set
            if (! elem.state.result_on_layer_is_set()) {
                if (elem.state.to_buildplate || (elem.state.distance_to_top < config.min_dtt_to_model && ! elem.state.supports_roof)) {
                    if (elem.state.to_buildplate) {
                        BOOST_LOG_TRIVIAL(warning) << "Uninitialized Influence area targeting " << elem.state.target_position.x() << "," << elem.state.target_position.y()
                                                   << ") "
                            "at target_height: " << elem.state.target_height << " layer: " << layer_idx;
                        tree_supports_show_error("Uninitialized support element! A branch could be missing or exist partially."sv, true);
                    }
                    // we dont need to remove yet the parents as they will have a lower dtt and also no result_on_layer set
                    elem.state.deleted = true;
                } else {
                    // set the point where the branch will be placed on the model
                    if (elem.state.to_model_gracious)
                        set_to_model_contact_to_model_gracious(volumes, config, move_bounds, elem, throw_on_cancel);
                    else
                        set_to_model_contact_simple(elem);
                }
            }
            if (! elem.state.deleted && ! elem.state.marked && elem.state.target_height == layer_idx)
                // Just a tip surface with no supporting element.
                elem.state.deleted = true;
            if (elem.state.deleted) {
                for (int32_t parent_idx : elem.parents)
                    // When the roof was not able to generate downwards enough, the top elements may have not moved, and have result_on_layer already set.
                    // As this branch needs to be removed => all parents result_on_layer have to be invalidated.
                    (*layer_above)[parent_idx].state.result_on_layer_reset();
            }
            if (! elem.state.deleted) {
                // Element is valid now setting points in the layer above and mark the parent nodes.
                set_points_on_areas(elem, layer_above);
            }
        }
        throw_on_cancel();
    }

#ifndef NDEBUG
    // Verify the tree connectivity including the branch slopes.
    for (LayerIndex layer_idx = 0; layer_idx + 1 < LayerIndex(move_bounds.size()); ++ layer_idx) {
        auto &layer = move_bounds[layer_idx];
        auto &above = move_bounds[layer_idx + 1];
        for (SupportElement &elem : layer)
            if (! elem.state.deleted) {
                for (int32_t iparent : elem.parents) {
                    SupportElement &parent = above[iparent];
                    assert(! parent.state.deleted);
                    assert(elem.state.result_on_layer_is_set() == parent.state.result_on_layer_is_set());
                    if (elem.state.result_on_layer_is_set()) {
                        double radius_increase = support_element_radius(config, elem) - support_element_radius(config, parent);
                        assert(radius_increase >= 0);
                        double shift = (elem.state.result_on_layer - parent.state.result_on_layer).cast<double>().norm();
                        //FIXME this assert fails a lot. Is it correct?
//                        assert(shift < radius_increase + 2. * config.maximum_move_distance_slow);
                    }
                }
            }
        }
#endif // NDEBUG

    remove_deleted_elements(move_bounds);

#ifndef NDEBUG
    // Verify the tree connectivity including the branch slopes.
    for (LayerIndex layer_idx = 0; layer_idx + 1 < LayerIndex(move_bounds.size()); ++ layer_idx) {
        auto &layer = move_bounds[layer_idx];
        auto &above = move_bounds[layer_idx + 1];
        for (SupportElement &elem : layer) {
            assert(! elem.state.deleted);
            for (int32_t iparent : elem.parents) {
                SupportElement &parent = above[iparent];
                assert(! parent.state.deleted);
                assert(elem.state.result_on_layer_is_set() == parent.state.result_on_layer_is_set());
                if (elem.state.result_on_layer_is_set()) {
                    double radius_increase = support_element_radius(config, elem) - support_element_radius(config, parent);
                    assert(radius_increase >= 0);
                    double shift = (elem.state.result_on_layer - parent.state.result_on_layer).cast<double>().norm();
                    //FIXME this assert fails a lot. Is it correct?
//                    assert(shift < radius_increase + 2. * config.maximum_move_distance_slow);
                }
            }
        }
    }
#endif // NDEBUG
}

template<bool flip_normals>
void triangulate_fan(indexed_triangle_set &its, int ifan, int ibegin, int iend)
{
    // at least 3 vertices, increasing order.
    assert(ibegin + 3 <= iend);
    assert(ibegin >= 0 && iend <= its.vertices.size());
    assert(ifan >= 0 && ifan < its.vertices.size());
    int num_faces = iend - ibegin;
    its.indices.reserve(its.indices.size() + num_faces * 3);
    for (int v = ibegin, u = iend - 1; v < iend; u = v ++) {
        if (flip_normals)
            its.indices.push_back({ ifan, u, v });
        else
            its.indices.push_back({ ifan, v, u });
    }
}

static void triangulate_strip(indexed_triangle_set &its, int ibegin1, int iend1, int ibegin2, int iend2)
{
    // at least 3 vertices, increasing order.
    assert(ibegin1 + 3 <= iend1);
    assert(ibegin1 >= 0 && iend1 <= its.vertices.size());
    assert(ibegin2 + 3 <= iend2);
    assert(ibegin2 >= 0 && iend2 <= its.vertices.size());
    int n1 = iend1 - ibegin1;
    int n2 = iend2 - ibegin2;
    its.indices.reserve(its.indices.size() + (n1 + n2) * 3);

    // For the first vertex of 1st strip, find the closest vertex on the 2nd strip.
    int istart2 = ibegin2;
    {
        const Vec3f &p1    = its.vertices[ibegin1];
        auto         d2min = std::numeric_limits<float>::max();
        for (int i = ibegin2; i < iend2; ++ i) {
            const Vec3f &p2 = its.vertices[i];
            const float d2  = (p2 - p1).squaredNorm();
            if (d2 < d2min) {
                d2min = d2;
                istart2 = i;
            }
        }
    }

    // Now triangulate the strip zig-zag fashion taking always the shortest connection if possible.
    for (int u = ibegin1, v = istart2; n1 > 0 || n2 > 0;) {
        bool take_first;
        int u2, v2;
        auto update_u2 = [&u2, u, ibegin1, iend1]() {
            u2 = u;
            if (++ u2 == iend1)
                u2 = ibegin1;
        };
        auto update_v2 = [&v2, v, ibegin2, iend2]() {
            v2 = v;
            if (++ v2 == iend2)
                v2 = ibegin2;
        };
        if (n1 == 0) {
            take_first = false;
            update_v2();
        } else if (n2 == 0) {
            take_first = true;
            update_u2();
        } else {
            update_u2();
            update_v2();
            float l1 = (its.vertices[u2] - its.vertices[v]).squaredNorm();
            float l2 = (its.vertices[v2] - its.vertices[u]).squaredNorm();
            take_first = l1 < l2;
        }
        if (take_first) {
            its.indices.push_back({ u, u2, v });
            -- n1;
            u = u2;
        } else {
            its.indices.push_back({ u, v2, v });
            -- n2;
            v = v2;
        }
    }
}

// Discretize 3D circle, append to output vector, return ranges of indices of the points added.
static std::pair<int, int> discretize_circle(const Vec3f &center, const Vec3f &normal, const float radius, const float eps, std::vector<Vec3f> &pts)
{
    // Calculate discretization step and number of steps.
    float angle_step = 2. * acos(1. - eps / radius);
    auto  nsteps     = int(ceil(2 * M_PI / angle_step));
    angle_step = 2 * M_PI / nsteps;

    // Prepare coordinate system for the circle plane.
    Vec3f x = normal.cross(Vec3f(0.f, -1.f, 0.f)).normalized();
    Vec3f y = normal.cross(x).normalized();
    assert(std::abs(x.cross(y).dot(normal) - 1.f) < EPSILON);

    // Discretize the circle.
    int begin = int(pts.size());
    pts.reserve(pts.size() + nsteps);
    float angle = 0;
    x *= radius;
    y *= radius;
    for (int i = 0; i < nsteps; ++ i) {
        pts.emplace_back(center + x * cos(angle) + y * sin(angle));
        angle += angle_step;
    }
    return { begin, int(pts.size()) };
}

// One closed tube along a continuous path: a bottom half sphere, the section circles on the bisector planes joined by
// zig-zag strips, and a top half sphere. Returns Z span of the generated mesh.
static std::pair<float, float> extrude_branch_tube(
    const std::vector<const SupportElement*>&path,
    const TreeSupportSettings               &config,
    const SlicingParameters                 &slicing_params,
    const std::vector<SupportElements>      &move_bounds,
    bool                                     has_root,
    indexed_triangle_set                    &result)
{
    Vec3d p1, p2, p3;
    Vec3d v1, v2;
    Vec3d nprev;
    Vec3d ncurrent;
    assert(path.size() >= 2);
    static constexpr const float eps = 0.015f;
    std::pair<int, int> prev_strip;
    float zmin = 0;
    float zmax = 0;

    for (size_t ipath = 1; ipath < path.size(); ++ ipath) {
        const SupportElement &prev    = *path[ipath - 1];
        const SupportElement &current = *path[ipath];
        assert(prev.state.layer_idx + 1 == current.state.layer_idx);
        p1 = to_3d(unscaled<double>(prev   .state.result_on_layer), layer_z(slicing_params, config, prev   .state.layer_idx));
        p2 = to_3d(unscaled<double>(current.state.result_on_layer), layer_z(slicing_params, config, current.state.layer_idx));
        v1 = (p2 - p1).normalized();
        if (ipath == 1) {
            nprev = v1;
            float radius     = unscaled<float>(support_element_radius(config, prev));
            if (has_root && prev.state.layer_idx == 0) {
                // Orca: Buildplate roots need a flat foot. A rounded cap can extend far
                // below the bed and make the first layer slice cut unrelated trunk geometry.
                const Vec3f normal(0.f, 0.f, 1.f);
                const Vec3f bottom_center(float(p1.x()), float(p1.y()), 0.f);
                const Vec3f top_center(float(p1.x()), float(p1.y()), float(p1.z()));
                int ifan = int(result.vertices.size());
                result.vertices.emplace_back(bottom_center);
                std::pair<int, int> bottom_strip = discretize_circle(bottom_center, normal, radius, eps, result.vertices);
                triangulate_fan<false>(result, ifan, bottom_strip.first, bottom_strip.second);
                prev_strip = discretize_circle(top_center, normal, radius, eps, result.vertices);
                triangulate_strip(result, bottom_strip.first, bottom_strip.second, prev_strip.first, prev_strip.second);
                zmin = 0.f;
            } else {
                // Extrude the bottom half sphere.
                float angle_step = 2. * acos(1. - eps / radius);
                auto  nsteps     = int(ceil(M_PI / (2. * angle_step)));
                angle_step       = M_PI / (2. * nsteps);
                int   ifan       = int(result.vertices.size());
                result.vertices.emplace_back((p1 - nprev * radius).cast<float>());
                zmin = result.vertices.back().z();
                float angle = angle_step;
                for (int i = 1; i < nsteps; ++ i, angle += angle_step) {
                    std::pair<int, int> strip = discretize_circle((p1 - nprev * radius * cos(angle)).cast<float>(), nprev.cast<float>(), radius * sin(angle), eps, result.vertices);
                    if (i == 1)
                        triangulate_fan<false>(result, ifan, strip.first, strip.second);
                    else
                        triangulate_strip(result, prev_strip.first, prev_strip.second, strip.first, strip.second);

                    prev_strip = strip;
                }
            }
        }
        if (ipath + 1 == path.size()) {
            // End of the tube.
            ncurrent = v1;
            // Extrude the top half sphere.
            float radius = unscaled<float>(support_element_radius(config, current));
            float angle_step = 2. * acos(1. - eps / radius);
            auto  nsteps = int(ceil(M_PI / (2. * angle_step)));
            angle_step = M_PI / (2. * nsteps);
            auto angle = float(M_PI / 2.);
            for (int i = 0; i < nsteps; ++ i, angle -= angle_step) {
                std::pair<int, int> strip = discretize_circle((p2 + ncurrent * radius * cos(angle)).cast<float>(), ncurrent.cast<float>(), radius * sin(angle), eps, result.vertices);
                triangulate_strip(result, prev_strip.first, prev_strip.second, strip.first, strip.second);
//                sprintf(fname, "d:\\temp\\meshes\\tree-partial-%d.obj", ++ irun);
//                its_write_obj(result, fname);
                prev_strip = strip;
            }
            int ifan = int(result.vertices.size());
            result.vertices.emplace_back((p2 + ncurrent * radius).cast<float>());
            zmax = result.vertices.back().z();
            triangulate_fan<true>(result, ifan, prev_strip.first, prev_strip.second);
//            sprintf(fname, "d:\\temp\\meshes\\tree-partial-%d.obj", ++ irun);
//            its_write_obj(result, fname);
        } else {
            const SupportElement &next = *path[ipath + 1];
            assert(current.state.layer_idx + 1 == next.state.layer_idx);
            p3 = to_3d(unscaled<double>(next.state.result_on_layer), layer_z(slicing_params, config, next.state.layer_idx));
            v2 = (p3 - p2).normalized();
            ncurrent = (v1 + v2).normalized();
            float radius = unscaled<float>(support_element_radius(config, current));
            std::pair<int, int> strip = discretize_circle(p2.cast<float>(), ncurrent.cast<float>(), radius, eps, result.vertices);
            triangulate_strip(result, prev_strip.first, prev_strip.second, strip.first, strip.second);
            prev_strip = strip;
//            sprintf(fname, "d:\\temp\\meshes\\tree-partial-%d.obj", ++irun);
//            its_write_obj(result, fname);
        }
    }

    return std::make_pair(zmin, zmax);
}

// Whether two section discs, each of a centre, a normal and a radius, intersect: each crosses the plane of the other and
// their chords on the line the two planes meet along overlap. Discs of nearly parallel normals stack, as along a straight
// tube. As in BambuStudio.
static bool section_circles_intersect(const Vec3d &p1, const Vec3d &n1, const double r1, const Vec3d &p2, const Vec3d &n2, const double r2)
{
    const double cos_tilt = std::clamp(n1.dot(n2), -1., 1.);
    const double sin_tilt = std::sqrt(std::max(0., 1. - cos_tilt * cos_tilt));
    if (sin_tilt < 1e-4)
        return false;
    // The signed distance of each centre from the plane of the other disc, which a disc reaches as far as r sin_tilt.
    const Vec3d  delta = p1 - p2;
    const double dist1 = n2.dot(delta);
    const double dist2 = n1.dot(delta);
    if (std::abs(dist1) > r1 * sin_tilt || std::abs(dist2) > r2 * sin_tilt)
        return false;
    // The half lengths of the chords on the line the planes meet along, n1 x n2 of length sin_tilt, and the distance
    // between their middles.
    const double axial = std::abs(n1.cross(n2).dot(delta)) / sin_tilt;
    const double h1    = std::sqrt(std::max(0., r1 * r1 - sqr(dist1 / sin_tilt)));
    const double h2    = std::sqrt(std::max(0., r2 * r2 - sqr(dist2 / sin_tilt)));
    return axial <= h1 + h2;
}

// The tube of a branch. Where two consecutive section circles intersect, at a sharp bend of a thick branch, the zig-zag
// strip between them folds over itself and the slices lose its area, leaving a gap: the path is split there, each such
// edge a closed capsule of its own between the runs on either side. The capsules overlap the runs at the nodes they
// share, as two branches overlap where they meet, which the clipping of the slices merges. Returns Z span of the
// generated mesh. As in BambuStudio.
static std::pair<float, float> extrude_branch(
    const std::vector<const SupportElement*>&path,
    const TreeSupportSettings               &config,
    const SlicingParameters                 &slicing_params,
    const std::vector<SupportElements>      &move_bounds,
    bool                                     has_root,
    indexed_triangle_set                    &result)
{
    const size_t n = path.size();
    if (n < 3)
        return extrude_branch_tube(path, config, slicing_params, move_bounds, has_root, result);
    // The section circle of each node: on the bisector plane in the middle of the path, as extrude_branch_tube() lays
    // them, and across the path at its ends.
    std::vector<Vec3d>  position(n), normal(n);
    std::vector<double> radius(n);
    for (size_t i = 0; i < n; ++ i) {
        position[i] = to_3d(unscaled<double>(path[i]->state.result_on_layer), layer_z(slicing_params, config, path[i]->state.layer_idx));
        radius[i]   = unscaled<double>(support_element_radius(config, *path[i]));
    }
    normal.front() = (position[1] - position[0]).normalized();
    normal.back()  = (position[n - 1] - position[n - 2]).normalized();
    for (size_t i = 1; i + 1 < n; ++ i)
        normal[i] = ((position[i] - position[i - 1]).normalized() + (position[i + 1] - position[i]).normalized()).normalized();
    std::vector<char> folds(n - 1, 0);
    bool              any = false;
    for (size_t k = 0; k + 1 < n; ++ k)
        if (section_circles_intersect(position[k], normal[k], radius[k], position[k + 1], normal[k + 1], radius[k + 1]))
            folds[k] = any = true;
    if (! any)
        return extrude_branch_tube(path, config, slicing_params, move_bounds, has_root, result);

    float                              zmin = std::numeric_limits<float>::max();
    float                              zmax = std::numeric_limits<float>::lowest();
    std::vector<const SupportElement*> piece;
    indexed_triangle_set               mesh;
    // The piece of the path from node begin to node end; only the first one may stand on the bed.
    auto extrude = [&](size_t begin, size_t end) {
        piece.assign(path.begin() + begin, path.begin() + end + 1);
        mesh.clear();
        const std::pair<float, float> span = extrude_branch_tube(piece, config, slicing_params, move_bounds, has_root && begin == 0, mesh);
        zmin = std::min(zmin, span.first);
        zmax = std::max(zmax, span.second);
        its_merge(result, mesh);
    };
    size_t run = 0;
    for (size_t k = 0; k + 1 < n; ++ k)
        if (folds[k]) {
            if (run < k)
                extrude(run, k);
            extrude(k, k + 1);
            run = k + 1;
        }
    if (run < n - 1)
        extrude(run, n - 1);
    return std::make_pair(zmin, zmax);
}


#ifdef TREE_SUPPORT_ORGANIC_NUDGE_NEW

// New version using per layer AABB trees of lines for nudging spheres away from an object.
static void organic_smooth_branches_avoid_collisions(
    const PrintObject                                   &print_object,
    const TreeModelVolumes                              &volumes,
    const TreeSupportSettings                           &config,
    std::vector<SupportElements>                        &move_bounds,
    const std::vector<std::pair<SupportElement*, int>>  &elements_with_link_down,
    const std::vector<size_t>                           &linear_data_layers,
    std::function<void()>                                throw_on_cancel)
{
    struct LayerCollisionCache {
        coord_t          min_element_radius{ std::numeric_limits<coord_t>::max() };
        bool             min_element_radius_known() const { return this->min_element_radius != std::numeric_limits<coord_t>::max(); }
        coord_t          collision_radius{ 0 };
        std::vector<Linef> lines;
        AABBTreeIndirect::Tree<2, double> aabbtree_lines;
        bool             empty() const { return this->lines.empty(); }
    };
    std::vector<LayerCollisionCache> layer_collision_cache;
    layer_collision_cache.reserve(1024);
    const SlicingParameters &slicing_params = print_object.slicing_parameters();
    for (const std::pair<SupportElement*, int>& element : elements_with_link_down) {
        LayerIndex layer_idx = element.first->state.layer_idx;
        if (size_t num_layers = layer_idx + 1; num_layers > layer_collision_cache.size()) {
            if (num_layers > layer_collision_cache.capacity())
                reserve_power_of_2(layer_collision_cache, num_layers);
            layer_collision_cache.resize(num_layers, {});
        }
        auto& l = layer_collision_cache[layer_idx];
        l.min_element_radius = std::min(l.min_element_radius, support_element_radius(config, *element.first));
    }

    throw_on_cancel();

    for (LayerIndex layer_idx = 0; layer_idx < LayerIndex(layer_collision_cache.size()); ++layer_idx)
        if (LayerCollisionCache& l = layer_collision_cache[layer_idx]; !l.min_element_radius_known())
            l.min_element_radius = 0;
        else {
            //FIXME
            l.min_element_radius = 0;
            std::optional<std::pair<coord_t, std::reference_wrapper<const Polygons>>> res = volumes.get_collision_lower_bound_area(layer_idx, l.min_element_radius);
            assert(res.has_value());
            l.collision_radius = res->first;
            Lines alines = to_lines(res->second.get());
            l.lines.reserve(alines.size());
            for (const Line &line : alines)
                l.lines.push_back({ unscaled<double>(line.a), unscaled<double>(line.b) });
            l.aabbtree_lines = AABBTreeLines::build_aabb_tree_over_indexed_lines(l.lines);
            throw_on_cancel();
        }

    struct CollisionSphere {
        const SupportElement& element;
        int                   element_below_id;
        const bool            locked;
        float                 radius;
        // Current position, when nudged away from the collision.
        Vec3f                 position;
        // Previous position, for Laplacian smoothing.
        Vec3f                 prev_position;
        //
        Vec3f                 last_collision;
        double                last_collision_depth;
        // Minimum Z for which the sphere collision will be evaluated.
        // Limited by the minimum sloping angle and by the bottom of the tree.
        float                 min_z{ -std::numeric_limits<float>::max() };
        // Maximum Z for which the sphere collision will be evaluated.
        // Limited by the minimum sloping angle and by the tip of the current branch.
        float                 max_z{ std::numeric_limits<float>::max() };
        uint32_t              layer_begin;
        uint32_t              layer_end;
    };

    std::vector<CollisionSphere> collision_spheres;
    collision_spheres.reserve(elements_with_link_down.size());
    for (const std::pair<SupportElement*, int> &element_with_link : elements_with_link_down) {
        const SupportElement &element   = *element_with_link.first;
        const int             link_down = element_with_link.second;
        collision_spheres.push_back({
            element,
            link_down,
            // locked
            element.parents.empty() || (link_down == -1 && element.state.layer_idx > 0),
            unscaled<float>(support_element_radius(config, element)),
            // 3D position
            to_3d(unscaled<float>(element.state.result_on_layer), float(layer_z(slicing_params, config, element.state.layer_idx)))
        });
        // Update min_z coordinate to min_z of the tree below.
        CollisionSphere &collision_sphere = collision_spheres.back();
        if (link_down != -1) {
            const size_t offset_below = linear_data_layers[element.state.layer_idx - 1];
            collision_sphere.min_z = collision_spheres[offset_below + link_down].min_z;
        } else
            collision_sphere.min_z = collision_sphere.position.z();
    }
    // Update max_z by propagating max_z from the tips of the branches.
    for (int collision_sphere_id = int(collision_spheres.size()) - 1; collision_sphere_id >= 0; -- collision_sphere_id) {
        CollisionSphere &collision_sphere = collision_spheres[collision_sphere_id];
        if (collision_sphere.element.parents.empty())
            // Tip
            collision_sphere.max_z = collision_sphere.position.z();
        else {
            // Below tip
            const size_t offset_above = linear_data_layers[collision_sphere.element.state.layer_idx + 1];
            for (auto iparent : collision_sphere.element.parents) {
                float parent_z = collision_spheres[offset_above + iparent].max_z;
//                    collision_sphere.max_z = collision_sphere.max_z == std::numeric_limits<float>::max() ? parent_z : std::max(collision_sphere.max_z, parent_z);
                collision_sphere.max_z = std::min(collision_sphere.max_z, parent_z);
            }
        }
    }
    // Update min_z / max_z to limit the search Z span of a given sphere for collision detection.
    for (CollisionSphere &collision_sphere : collision_spheres) {
        //FIXME limit the collision span by the tree slope.
        collision_sphere.min_z = std::max(collision_sphere.min_z, collision_sphere.position.z() - collision_sphere.radius);
        collision_sphere.max_z = std::min(collision_sphere.max_z, collision_sphere.position.z() + collision_sphere.radius);
        collision_sphere.layer_begin = std::min(collision_sphere.element.state.layer_idx, layer_idx_ceil(slicing_params, config, collision_sphere.min_z));
        assert(collision_sphere.layer_begin < layer_collision_cache.size());
        collision_sphere.layer_end   = std::min(LayerIndex(layer_collision_cache.size()), std::max(collision_sphere.element.state.layer_idx, layer_idx_floor(slicing_params, config, collision_sphere.max_z)) + 1);
    }

    throw_on_cancel();

    static constexpr const double collision_extra_gap = 0.1;
    static constexpr const double max_nudge_collision_avoidance = 0.5;
    static constexpr const double max_nudge_smoothing = 0.2;
    static constexpr const size_t num_iter = 100; // 1000;

    // Orca: 
    // Collision and Laplacian smoothing run iteratively; keep each candidate reachable from linked upper/lower layers to avoid accumulated drift.
    auto limit_candidate_to_linked_layers = [&collision_spheres, &linear_data_layers, &config](const size_t collision_sphere_id, Vec2d candidate) {
        auto constrain_to_anchor = [](Vec2d candidate, const Vec2d &current_pos, const Vec2d &anchor, double allowed_shift) {
            const Vec2d delta = candidate - anchor;
            const double candidate_dist = delta.norm();
            const double current_dist   = (current_pos - anchor).norm();
            allowed_shift = std::max(allowed_shift, current_dist);
            return candidate_dist > allowed_shift && candidate_dist > EPSILON ?
                anchor + delta * (allowed_shift / candidate_dist) :
                candidate;
        };

        const CollisionSphere &sphere = collision_spheres[collision_sphere_id];
        const LayerIndex layer_idx = sphere.element.state.layer_idx;
        const Vec2d current_pos = to_2d(sphere.position).cast<double>();
        const double current_radius = double(support_element_radius(config, sphere.element));
        const double maximum_move_distance_slow = double(config.maximum_move_distance_slow);

        if (sphere.element_below_id != -1 && layer_idx > 0) {
            const size_t lower_id = linear_data_layers[layer_idx - 1] + size_t(sphere.element_below_id);
            if (lower_id < collision_spheres.size()) {
                const CollisionSphere &lower = collision_spheres[lower_id];
                const double lower_radius = double(support_element_radius(config, lower.element));
                const double allowed_shift = unscaled<double>(std::max(0., lower_radius - current_radius) + maximum_move_distance_slow);
                candidate = constrain_to_anchor(candidate, current_pos, to_2d(lower.prev_position).cast<double>(), allowed_shift);
            }
        }

        const LayerIndex upper_layer_idx = layer_idx + 1;
        if (!sphere.element.parents.empty() && upper_layer_idx < LayerIndex(linear_data_layers.size())) {
            const size_t upper_offset = linear_data_layers[upper_layer_idx];
            for (int32_t parent_idx : sphere.element.parents) {
                const size_t upper_id = upper_offset + size_t(parent_idx);
                if (upper_id >= collision_spheres.size())
                    continue;
                const CollisionSphere &upper = collision_spheres[upper_id];
                const double upper_radius = double(support_element_radius(config, upper.element));
                const double allowed_shift = unscaled<double>(std::max(0., current_radius - upper_radius) + maximum_move_distance_slow);
                candidate = constrain_to_anchor(candidate, current_pos, to_2d(upper.prev_position).cast<double>(), allowed_shift);
            }
        }

        return candidate;
    };

    for (size_t iter = 0; iter < num_iter; ++ iter) {
        // Back up prev position before Laplacian smoothing.
        for (CollisionSphere &collision_sphere : collision_spheres)
            collision_sphere.prev_position = collision_sphere.position;
        std::atomic<size_t> num_moved{ 0 };
        tbb::parallel_for(tbb::blocked_range<size_t>(0, collision_spheres.size()),
            [&collision_spheres, &layer_collision_cache, &slicing_params, &config, &linear_data_layers, &num_moved, &throw_on_cancel, &limit_candidate_to_linked_layers](const tbb::blocked_range<size_t> range) {
            for (size_t collision_sphere_id = range.begin(); collision_sphere_id < range.end(); ++ collision_sphere_id)
                if (CollisionSphere &collision_sphere = collision_spheres[collision_sphere_id]; ! collision_sphere.locked) {
                    // Calculate collision of multiple 2D layers against a collision sphere.
                    collision_sphere.last_collision_depth = - std::numeric_limits<double>::max();
                    for (uint32_t layer_id = collision_sphere.layer_begin; layer_id != collision_sphere.layer_end; ++ layer_id) {
                        double dz = (layer_id - collision_sphere.element.state.layer_idx) * slicing_params.layer_height;
                        if (double r2 = sqr(collision_sphere.radius) - sqr(dz); r2 > 0) {
                            if (const LayerCollisionCache &layer_collision_cache_item = layer_collision_cache[layer_id]; ! layer_collision_cache_item.empty()) {
                                size_t hit_idx_out;
                                Vec2d  hit_point_out;
                                if (double dist = sqrt(AABBTreeLines::squared_distance_to_indexed_lines(
                                    layer_collision_cache_item.lines, layer_collision_cache_item.aabbtree_lines, Vec2d(to_2d(collision_sphere.position).cast<double>()),
                                    hit_idx_out, hit_point_out, r2)); dist >= 0.) {
                                    double collision_depth = sqrt(r2) - dist;
                                    if (collision_depth > collision_sphere.last_collision_depth) {
                                        collision_sphere.last_collision_depth = collision_depth;
                                        collision_sphere.last_collision = to_3d(hit_point_out.cast<float>(), float(layer_z(slicing_params, config, layer_id)));
                                    }
                                }
                            }
                        }
                    }
                    if (collision_sphere.last_collision_depth > 0) {
                        // Collision detected to be removed.
                        // Nudge the circle center away from the collision.
                        if (collision_sphere.last_collision_depth > EPSILON)
                            // a little bit of hysteresis to detect end of
                            ++ num_moved;
                        // Limit collision-avoidance nudge per iteration.
                        double nudge_dist = std::min(std::max(0., collision_sphere.last_collision_depth + collision_extra_gap), max_nudge_collision_avoidance);
                        Vec2d nudge_vector = (to_2d(collision_sphere.position) - to_2d(collision_sphere.last_collision)).cast<double>().normalized() * nudge_dist;
                        Vec2d candidate = to_2d(collision_sphere.position).cast<double>() + nudge_vector * nudge_dist;
                        candidate = limit_candidate_to_linked_layers(collision_sphere_id, candidate);
                        collision_sphere.position.head<2>() = candidate.cast<float>();
                    }
                    // Laplacian smoothing
                    Vec2d avg{ 0, 0 };
                    //const SupportElements &above = move_bounds[collision_sphere.element.state.layer_idx + 1];
                    const size_t           offset_above = linear_data_layers[collision_sphere.element.state.layer_idx + 1];
                    double weight = 0.;
                    for (auto iparent : collision_sphere.element.parents) {
                        double w = collision_sphere.radius;
                        avg += w * to_2d(collision_spheres[offset_above + iparent].prev_position.cast<double>());
                        weight += w;
                    }
                    if (collision_sphere.element_below_id != -1) {
                        const size_t offset_below = linear_data_layers[collision_sphere.element.state.layer_idx - 1];
                        const double w = weight; //  support_element_radius(config, move_bounds[element.state.layer_idx - 1][below]);
                        avg += w * to_2d(collision_spheres[offset_below + collision_sphere.element_below_id].prev_position.cast<double>());
                        weight += w;
                    }
                    avg /= weight;
                    static constexpr const double smoothing_factor = 0.5;
                    Vec2d old_pos = to_2d(collision_sphere.position).cast<double>();
                    Vec2d new_pos = (1. - smoothing_factor) * old_pos + smoothing_factor * avg;
                    Vec2d shift   = new_pos - old_pos;
                    double nudge_dist_max = shift.norm();
                    // Limit Laplacian smoothing nudge per iteration.
                    double nudge_dist = std::min(std::max(0., nudge_dist_max), max_nudge_smoothing);
                    if (nudge_dist > 0.) {
                        Vec2d candidate = old_pos + shift * (nudge_dist / nudge_dist_max);
                        candidate = limit_candidate_to_linked_layers(collision_sphere_id, candidate);
                        collision_sphere.position.head<2>() = candidate.cast<float>();
                    }

                    throw_on_cancel();
                }
        });
#if 0
        std::vector<double> stat;
        for (CollisionSphere& collision_sphere : collision_spheres)
            if (!collision_sphere.locked)
                stat.emplace_back(collision_sphere.last_collision_depth);
        std::sort(stat.begin(), stat.end());
        printf("iteration: %d, moved: %d, collision depth: min %lf, max %lf, median %lf\n", int(iter), int(num_moved), stat.front(), stat.back(), stat[stat.size() / 2]);
#endif
        if (num_moved == 0)
            break;
    }

    for (size_t i = 0; i < collision_spheres.size(); ++ i)
        elements_with_link_down[i].first->state.result_on_layer = scaled<coord_t>(to_2d(collision_spheres[i].position));
}
#else // TREE_SUPPORT_ORGANIC_NUDGE_NEW
// Old version using OpenVDB, works but it is extremely slow for complex meshes.
static void organic_smooth_branches_avoid_collisions(
    const PrintObject                                   &print_object,
    const TreeModelVolumes                              &volumes,
    const TreeSupportSettings                           &config,
    std::vector<SupportElements>                        &move_bounds,
    const std::vector<std::pair<SupportElement*, int>>  &elements_with_link_down,
    const std::vector<size_t>                           &linear_data_layers,
    std::function<void()>                                throw_on_cancel)
{
    TriangleMesh mesh = print_object.model_object()->raw_mesh();
    mesh.transform(print_object.trafo_centered());
    double scale = 10.;
    openvdb::FloatGrid::Ptr grid = mesh_to_grid(mesh.its, openvdb::math::Transform{}, scale, 0., 0.);
    std::unique_ptr<openvdb::tools::ClosestSurfacePoint<openvdb::FloatGrid>> closest_surface_point = openvdb::tools::ClosestSurfacePoint<openvdb::FloatGrid>::create(*grid);
    std::vector<openvdb::Vec3R> pts, prev, projections;
    std::vector<float> distances;
    for (const std::pair<SupportElement*, int>& element : elements_with_link_down) {
        Vec3d pt = to_3d(unscaled<double>(element.first->state.result_on_layer), layer_z(print_object.slicing_parameters(), config, element.first->state.layer_idx)) * scale;
        pts.push_back({ pt.x(), pt.y(), pt.z() });
    }

    const double collision_extra_gap = 1. * scale;
    const double max_nudge_collision_avoidance = 2. * scale;
    const double max_nudge_smoothing = 1. * scale;

    static constexpr const size_t num_iter = 100; // 1000;
    for (size_t iter = 0; iter < num_iter; ++ iter) {
        prev = pts;
        projections = pts;
        distances.assign(pts.size(), std::numeric_limits<float>::max());
        closest_surface_point->searchAndReplace(projections, distances);
        size_t num_moved = 0;
        for (size_t i = 0; i < projections.size(); ++ i) {
            const SupportElement &element = *elements_with_link_down[i].first;
            const int            below    = elements_with_link_down[i].second;
            const bool           locked   = (below == -1 && element.state.layer_idx > 0) || element.state.locked();
            if (! locked && pts[i] != projections[i]) {
                // Nudge the circle center away from the collision.
                Vec3d v{ projections[i].x() - pts[i].x(), projections[i].y() - pts[i].y(), projections[i].z() - pts[i].z() };
                double depth = v.norm();
                assert(std::abs(distances[i] - depth) < EPSILON);
                double radius = unscaled<double>(support_element_radius(config, element)) * scale;
                if (depth < radius) {
                    // Collision detected to be removed.
                    ++ num_moved;
                    double dxy = sqrt(sqr(radius) - sqr(v.z()));
                    double nudge_dist_max = dxy - std::hypot(v.x(), v.y())
                        //FIXME 1mm gap
                        + collision_extra_gap;
                    // Shift by maximum 2mm.
                    double nudge_dist = std::min(std::max(0., nudge_dist_max), max_nudge_collision_avoidance);
                    Vec2d nudge_v = to_2d(v).normalized() * (- nudge_dist);
                    pts[i].x() += nudge_v.x();
                    pts[i].y() += nudge_v.y();
                }
            }
            // Laplacian smoothing
            if (! locked && ! element.parents.empty()) {
                Vec2d avg{ 0, 0 };
                const SupportElements &above = move_bounds[element.state.layer_idx + 1];
                const size_t           offset_above = linear_data_layers[element.state.layer_idx + 1];
                double weight = 0.;
                for (auto iparent : element.parents) {
                    double w = support_element_radius(config, above[iparent]);
                    avg.x() += w * prev[offset_above + iparent].x();
                    avg.y() += w * prev[offset_above + iparent].y();
                    weight += w;
                }
                size_t cnt = element.parents.size();
                if (below != -1) {
                    const size_t offset_below = linear_data_layers[element.state.layer_idx - 1];
                    const double w = weight; //  support_element_radius(config, move_bounds[element.state.layer_idx - 1][below]);
                    avg.x() += w * prev[offset_below + below].x();
                    avg.y() += w * prev[offset_below + below].y();
                    ++ cnt;
                    weight += w;
                }
                //avg /= double(cnt);
                avg /= weight;
                static constexpr const double smoothing_factor = 0.5;
                Vec2d old_pos{ pts[i].x(), pts[i].y() };
                Vec2d new_pos = (1. - smoothing_factor) * old_pos + smoothing_factor * avg;
                Vec2d shift = new_pos - old_pos;
                double nudge_dist_max = shift.norm();
                // Shift by maximum 1mm, less than the collision avoidance factor.
                double nudge_dist = std::min(std::max(0., nudge_dist_max), max_nudge_smoothing);
                Vec2d nudge_v = shift.normalized() * nudge_dist;
                pts[i].x() += nudge_v.x();
                pts[i].y() += nudge_v.y();
            }
        }
//            printf("iteration: %d, moved: %d\n", int(iter), int(num_moved));
        if (num_moved == 0)
            break;
    }

    for (size_t i = 0; i < projections.size(); ++ i) {
        elements_with_link_down[i].first->state.result_on_layer.x() = scaled<coord_t>(pts[i].x()) / scale;
        elements_with_link_down[i].first->state.result_on_layer.y() = scaled<coord_t>(pts[i].y()) / scale;
    }
}
#endif // TREE_SUPPORT_ORGANIC_NUDGE_NEW

// Tips are placed in the overhang widened by the tip radius, beside the model. A branch on its way
// down from higher tips can pass there and cover such a tip, so the tip's roof lies inside the branch.
// A roof inside the body of its layer, over which the body of the layer above continues as base rather
// than as roof, is inside the support and becomes branch body. A roof in a hole of the body, at the
// bottom of a cavity between branches, stays. Walking down from the top removes a stack of such roofs.
// The bottom interfaces, which rise from the bottom contacts inside the body by design, stay, but no roof on them does.
// All it reads of the bodies are their outlines, copied before beside is let at them.
void organic_remove_roofs_inside_branches(SupportGeneratorLayersPtr &top_contacts,
    SupportGeneratorLayersPtr &interface_layers, SupportGeneratorLayersPtr &base_interface_layers,
    const SupportGeneratorLayersPtr &intermediate_layers, coord_t line_width, bool sparse, bool own_filament,
    const std::function<void()> &beside)
{
    struct Level {
        coordf_t                            bottom_z { 0. };
        const SupportGeneratorLayer        *body { nullptr };
        // Of the body, where the level is in a run below.
        Polygons                            outlines;
        std::vector<SupportGeneratorLayer*> roofs;
        // What of the roofs is a bottom interface.
        Polygons                            bottom_interfaces;
    };
    std::map<coord_t, Level> levels;
    for (const SupportGeneratorLayer *layer : intermediate_layers)
        if (layer != nullptr) {
            Level &level   = levels[scaled<coord_t>(layer->print_z)];
            level.bottom_z = layer->bottom_z;
            level.body     = layer;
        }
    for (const SupportGeneratorLayersPtr *roofs : { &top_contacts, &interface_layers, &base_interface_layers })
        for (SupportGeneratorLayer *layer : *roofs)
            if (layer != nullptr && ! layer->polygons.empty()) {
                Level &level   = levels[scaled<coord_t>(layer->print_z)];
                level.bottom_z = layer->bottom_z;
                level.roofs.push_back(layer);
                append(level.bottom_interfaces, layer->bottom_interface_polygons);
            }
    const auto remove_roofs = [&](const Level &above, const Level &level) {
        Polygons roofs_above;
        for (const SupportGeneratorLayer *roof : above.roofs)
            append(roofs_above, roof->polygons);
        const Polygons inside_branch = offset(intersection(level.outlines,
            diff(above.outlines, roofs_above)), float(SCALED_EPSILON));
        if (inside_branch.empty())
            return;
        // Of a dense roof only fully covered parts go, allowing the clipping tolerance. Even a thin outside tail may
        // print a long interface line; opening it by a line's radius would erase that load-bearing part.
        // Cutting a roof that the branch covers in part would break it into unprintable shreds, and a dense one carries
        // the branch. Between the lines of a sparse one the branch would hang, and to a dense one of another filament
        // it hardly holds: a thin branch would break there. So what it covers of these goes as well, except beside a
        // rest narrower than a line, which keeps a line of the roof to be printed with if it lies outside the body of
        // this layer or in a contact of another filament.
        // The walls of the layer above run along the outline of its body. A roof part also stays where
        // such a wall has no outline of this layer's body below, as the roof is all that carries it.
        // Of a part cut where it is covered, only a line under the wall does.
        Polygons roofs_here;
        // The contacts, where the base prints with another filament and would stick to the model in their place.
        Polygons contacts_apart;
        for (const SupportGeneratorLayer *roof : level.roofs) {
            append(roofs_here, roof->polygons);
            if (own_filament && roof->layer_type == SupporLayerType::TopContact)
                append(contacts_apart, roof->polygons);
        }
        const Polygons &body_here  = level.outlines;
        const Polygons &body_above = above.outlines;
        // Each part of the roofs, what of it the branch covers, nothing where it stays, and the rest.
        struct RoofPart {
            Polygons polygons, rest;
        };
        std::vector<RoofPart> roof_parts;
        for (ExPolygon &part : union_ex(roofs_here))
            roof_parts.push_back({ to_polygons(std::move(part)), {} });
        tbb::parallel_for(size_t(0), roof_parts.size(), [&](const size_t k) {
            auto &[polygons, rest] = roof_parts[k];
            // A bottom interface stays. A dense part holding one stays whole, as one the branch covers in part does.
            if (! intersection(polygons, level.bottom_interfaces).empty()) {
                if (! sparse && ! own_filament) {
                    polygons.clear();
                    return;
                }
                polygons = diff(polygons, level.bottom_interfaces);
            }
            rest = diff(polygons, inside_branch);
            if (! rest.empty()) {
                if (! sparse && ! own_filament)
                    polygons.clear();
                else
                    polygons = intersection(polygons, inside_branch);
            }
        });
        const auto goes = [](const RoofPart &part) { return ! part.polygons.empty(); };
        if (std::none_of(roof_parts.begin(), roof_parts.end(), goes))
            return;
        // The walls of this layer, and the strip a line wide the walls of the layer above run in.
        Polygons walls_here, wall_strip_above;
        tbb::parallel_invoke(
            [&] { walls_here = diff(offset(body_here, float(line_width)), offset(body_here, - float(line_width))); },
            [&] {
                if (std::any_of(roof_parts.begin(), roof_parts.end(),
                        [&goes](const RoofPart &part) { return goes(part) && ! part.rest.empty(); }))
                    wall_strip_above = diff(body_above, offset(body_above, - float(line_width)));
            });
        tbb::parallel_for(size_t(0), roof_parts.size(), [&](const size_t k) {
            auto &[polygons, rest] = roof_parts[k];
            if (polygons.empty())
                return;
            if (! rest.empty()) {
                const float half_line = 0.5f * float(line_width);
                // What of the rest is narrower than a line.
                Polygons shreds = opening(diff(rest, opening(rest, half_line)), float(SCALED_EPSILON));
                // Where the branch leans, its body on this layer reaches past the one above by such a strip. It prints
                // as body too, so it goes with what the branch covers, unless it may touch the model as a contact and
                // the base, of another filament, would stick to it.
                if (Polygons leaning = diff(intersection(shreds, body_here), contacts_apart); ! leaning.empty()) {
                    leaning  = offset(leaning, float(SCALED_EPSILON));
                    polygons = union_(polygons, leaning);
                    shreds   = opening(diff(shreds, leaning), float(SCALED_EPSILON));
                }
                // What stays of the covered area: a line of the roof beside each shred of the rest, and one under each
                // wall of the layer above that only the roof carries, unless the wall is a crumb no longer than 1 mm.
                Polygons       kept    = offset(shreds, float(line_width));
                const Polygons carried = diff(intersection(polygons, wall_strip_above), walls_here);
                // Where the roof ends under the wall, the line may be too narrow to be printed. It is not widened: the
                // base prints its wall along it, which carries the wall above, and would print it further away.
                for (const ExPolygon &wall : union_ex(opening(carried, 0.5f * half_line)))
                    if (wall.area() > scaled<double>(1.) * double(line_width))
                        append(kept, offset(wall, float(SCALED_EPSILON)));
                polygons = intersection(opening(diff(polygons, kept), half_line), polygons);
            } else if (const Polylines walls_above =
                           intersection_pl(body_above, offset(polygons, -0.5f * float(line_width)));
                       total_length(diff_pl(walls_above, walls_here)) > double(line_width))
                polygons.clear();
        });
        Polygons inside;
        for (RoofPart &part : roof_parts)
            append(inside, std::move(part.polygons));
        if (inside.empty())
            return;
        for (SupportGeneratorLayer *roof : level.roofs)
            roof->polygons = diff(roof->polygons, inside);
    };
    // The levels with a roof under a body, each with the one above it, in runs of such levels next to each other: what
    // goes of a level depends on what is left of the roofs of the one above, so each run goes down.
    std::vector<std::vector<std::pair<const Level*, const Level*>>> runs;
    bool   in_run = false;
    Level *above  = nullptr;
    for (auto it = levels.rbegin(); it != levels.rend(); ++ it) {
        Level     &level = it->second;
        const bool under = above != nullptr && ! level.roofs.empty() && level.body != nullptr &&
            above->body != nullptr && std::abs(above->bottom_z - unscaled(it->first)) <= EPSILON;
        if (under) {
            if (! in_run) {
                runs.emplace_back();
                above->outlines = above->body->polygons;
            }
            level.outlines = level.body->polygons;
            runs.back().emplace_back(above, &level);
        }
        in_run = under;
        above  = &level;
    }
    // A thread waiting for others within one of the two takes up nothing of the other meanwhile.
    tbb::parallel_invoke(
        [&] {
            tbb::this_task_arena::isolate([&] {
                tbb::parallel_for(size_t(0), runs.size(), [&](const size_t i) {
                    for (const auto &[above, level] : runs[i])
                        remove_roofs(*above, *level);
                });
            });
        },
        [&] {
            if (beside)
                tbb::this_task_arena::isolate([&] { beside(); });
        });
    for (SupportGeneratorLayersPtr *roofs : { &top_contacts, &interface_layers, &base_interface_layers })
        roofs->erase(std::remove_if(roofs->begin(), roofs->end(), [](const SupportGeneratorLayer *layer) { return layer == nullptr || layer->polygons.empty(); }), roofs->end());
    // A base interface prints as the body does, over a bottom interface too. Its layer keeps no record of one from
    // here on: where it prints nothing, it gives way to the body, see organic_leave_out_silent_roofs().
    for (SupportGeneratorLayer *layer : base_interface_layers)
        layer->bottom_interface_polygons.clear();
}

// A branch that merges into a trunk from inside stands in a hole of the trunk's body under the body of the
// layer above. In a hollow trunk the walls of the hole and of the branch carry nothing, and they break up
// the fill of a filled base. So a hole is filled where the body of the layer above covers it, together with
// everything inside: a hole that goes on up keeps the part under the hole above where it is wider than a
// line, and the walls above then stand on its walls. A hole that the model passes through stays. A gap
// narrower than two lines, a slit that opens to the outside or between two bodies, is filled where the body
// above covers it, but not elsewhere, as it may be the notch where two branches meet. Where two branches merge
// going down, such a notch closes into a hole, which may go on down for a few layers before it closes over a solid
// body, and the wall of its lowest layer stands on nothing in a hollow trunk. So a pocket of holes narrower than
// two lines, whose top does not go on above as a hole, is filled over its whole height where it closes over a
// solid body. Walking down from the top fills a hole over its whole height.
// So it would fill the room between branches leaning together over it going up, down to where they stand apart. The
// walls of a hollow body then close over the gaps between them, but a filled body would print a disc over nothing. In
// a filled one, what of a hole is wider than four lines stays open, up to where the branches come as close as that.
void organic_fill_covered_holes(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &model,
    const coord_t line_width, const bool hollow, const std::function<void()> &throw_on_cancel,
    const std::function<void()> &before, const std::function<void(size_t)> &after)
{
    assert(bodies.size() == model.size());
    const auto holes_of = [](ExPolygons &&parts) {
        Polygons holes;
        for (ExPolygon &part : parts)
            for (Polygon &hole : part.holes) {
                hole.make_counter_clockwise();
                holes.push_back(std::move(hole));
            }
        return holes;
    };
    // What closing a layer fills, and the holes it leaves, found for all of them side by side: going down, a layer is
    // closed again only where a pocket of one above was filled into it.
    struct Closed {
        Polygons gaps, holes;
    };
    const auto close = [&](const size_t i) {
        const Polygons closed = closing(bodies[i]->polygons, float(line_width));
        return Closed{ diff(closed, bodies[i]->polygons), holes_of(union_ex(closed)) };
    };
    // What of the outlines lies near a hole, to tell whether they meet or cover it: told by whole layers, the many
    // holes of a wide layer would take almost all of the time. What is left of a hole is cut by the whole of them, as
    // an outline cut may move a point by rounding.
    const auto near = [](const NearPolygons &outlines, const Polygons &area) {
        const BoundingBox box = get_extents(area).inflated(SCALED_EPSILON);
        return organic_outlines_into_box(outlines.around({ box }), box);
    };
    std::vector<std::optional<Closed>> closed_layers(bodies.size());
    const auto close_layers = [&](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i < range.end(); ++ i) {
            if (throw_on_cancel)
                throw_on_cancel();
            if (bodies[i] == nullptr)
                continue;
            const auto above = std::find_if(bodies.begin() + i + 1, bodies.end(),
                [](const SupportGeneratorLayer *layer) { return layer != nullptr; });
            if (above != bodies.end() && std::abs((*above)->bottom_z - bodies[i]->print_z) < EPSILON)
                closed_layers[i] = close(i);
        }
    };
    tbb::parallel_invoke(
        [&] {
            tbb::parallel_for(tbb::blocked_range<size_t>(0, bodies.size(), 1), close_layers, tbb::simple_partitioner());
        },
        [&] {
            if (before)
                before();
        });
    const SupportGeneratorLayer *above = nullptr;
    // The holes of the layer above, where they are known.
    std::optional<Polygons>      above_holes;
    const auto fill_layer = [&](const size_t i) {
        if (throw_on_cancel)
            throw_on_cancel();
        SupportGeneratorLayer *layer = bodies[i];
        if (layer == nullptr)
            return;
        std::optional<Polygons> layer_holes;
        if (above != nullptr && std::abs(above->bottom_z - layer->print_z) < EPSILON) {
            if (! closed_layers[i])
                closed_layers[i] = close(i);
            Closed                closed = std::move(*closed_layers[i]);
            closed_layers[i].reset();
            Polygons              covered = diff(intersection(closed.gaps, above->polygons), model[i]);
            std::vector<Polygons> filled(closed.holes.size());
            NearPolygons          above_near, model_near;
            above_near.append(above->polygons);
            model_near.append(model[i]);
            tbb::parallel_for(size_t(0), filled.size(), [&](const size_t k) {
                const Polygons area{ std::move(closed.holes[k]) };
                if (intersection(area, near(model_near, area)).empty()) {
                    Polygons open;
                    if (! diff(area, near(above_near, area)).empty())
                        open = opening(diff(area, above->polygons), 0.5f * float(line_width));
                    if (! hollow)
                        append(open, opening(diff(area, layer->polygons), 2.f * float(line_width)));
                    filled[k] = diff(area, open);
                }
            });
            for (Polygons &area : filled)
                append(covered, std::move(area));
            if (! covered.empty())
                layer->polygons = union_(layer->polygons, covered);
            // The closed bottom of a notch: a pocket of holes narrower than two lines, not going on above as a hole,
            // that closes going down over a solid body.
            Polygons pockets;
            if (! above_holes)
                above_holes = holes_of(union_ex(above->polygons));
            // The parts of the bodies below, kept until a pocket filled into them changes them.
            std::map<size_t, ExPolygons> parts_below;
            const auto parts_of = [&parts_below, &bodies](size_t j) -> const ExPolygons & {
                auto it = parts_below.find(j);
                if (it == parts_below.end())
                    it = parts_below.emplace(j, union_ex(bodies[j]->polygons)).first;
                return it->second;
            };
            // The holes of a body under the open part of a pocket, if they are all narrower than two lines.
            const auto narrow_holes = [line_width](const ExPolygons &parts, const Polygons &solid, const Polygons &open, bool &narrow) {
                const BoundingBox where = get_extents(open);
                Polygons          result;
                for (const ExPolygon &part : parts)
                    if (get_extents(part.contour).overlap(where))
                        for (const Polygon &hole : part.holes) {
                            if (! get_extents(hole).overlap(where))
                                continue;
                            Polygons area{ hole };
                            area.front().make_counter_clockwise();
                            if (intersection(area, open).empty())
                                continue;
                            narrow &= opening(area, float(line_width)).empty() && intersection(area, solid).empty();
                            append(result, std::move(area));
                        }
                return result;
            };
            layer_holes = holes_of(union_ex(layer->polygons));
            NearPolygons      above_holes_near;
            above_holes_near.append(*above_holes);
            std::vector<char> narrow_top(layer_holes->size(), 0);
            tbb::parallel_for(size_t(0), narrow_top.size(), [&](const size_t k) {
                const Polygons area{ (*layer_holes)[k] };
                narrow_top[k] = opening(area, float(line_width)).empty() &&
                    intersection(area, near(model_near, area)).empty() &&
                    intersection(diff(area, near(above_near, area)), near(above_holes_near, area)).empty();
            });
            for (size_t top = 0; top < narrow_top.size(); ++ top) {
                if (! narrow_top[top])
                    continue;
                std::vector<std::pair<size_t, Polygons>> pocket{ { i, Polygons{ (*layer_holes)[top] } } };
                bool closes = false;
                for (size_t j = i; j -- > 0 && bodies[j] != nullptr &&
                     std::abs(bodies[j]->print_z - bodies[j + 1]->bottom_z) < EPSILON;) {
                    const Polygons open = opening(diff(pocket.back().second, bodies[j]->polygons),
                        0.5f * float(line_width));
                    if (open.empty()) {
                        closes = true;
                        break;
                    }
                    bool narrow = true;
                    Polygons next = narrow_holes(parts_of(j), model[j], open, narrow);
                    if (! narrow || ! opening(diff(open, next), 0.5f * float(line_width)).empty())
                        break;
                    pocket.emplace_back(j, std::move(next));
                }
                if (closes) {
                    append(pockets, std::move(pocket.front().second));
                    for (size_t k = 1; k < pocket.size(); ++ k) {
                        const size_t j = pocket[k].first;
                        bodies[j]->polygons = union_(bodies[j]->polygons, pocket[k].second);
                        parts_below.erase(j);
                        closed_layers[j].reset();
                    }
                }
            }
            if (! pockets.empty()) {
                layer->polygons = union_(layer->polygons, pockets);
                layer_holes.reset();
            }
        }
        above       = layer;
        above_holes = std::move(layer_holes);
    };
    // Filling a layer reads the one above it and changes none above itself, so what follows may meanwhile go on with
    // the one two above.
    for (size_t i = bodies.size(); i -- > 0;)
        if (after && i + 2 < bodies.size())
            tbb::parallel_invoke([&] { fill_layer(i); }, [&] { after(i + 2); });
        else
            fill_layer(i);
}

// What the fill prints nothing of in roof, printed in loops or, with roof_lines, in lines, see below.
static Polygons organic_roof_silent(const Polygons &roof, coord_t line_width, coord_t roof_line_width,
    coord_t layer_height, coord_t roof_loop_clip, bool roof_lines);

// What generate_raft_base() cuts the first layer by, gap round the model of it.
static Polygons organic_first_layer_trimming(const Polygons &first_model, const coord_t gap)
{
    return offset(first_model, float(gap), jtSquare, 0.);
}

// How many layers from the bed up organic_keep_off_first_layer_gap() reads and changes, of those there are.
static size_t organic_layers_off_first_layer_gap(const coord_t gap, const coord_t rate)
{
    return size_t(gap / rate) + 2;
}

// The first layer on the bed keeps the first layer gap from the model, which generate_raft_base() cuts out of its
// bodies once they are drawn, while the layers above come as near the model as the least XY distance lets them: at fine
// layers the beads of the second layer would print over the gap, over nothing. So the bodies of the first layer are cut
// by the gap here, and going up, the bodies and the roofs of each layer above keep within rate of the support of the
// layer below over it, the bodies without their parts narrower than a line, as organic_limit_body_growth() reaches from
// them, until that reach has crossed the gap. The roofs of the first layer, which it does not cut, stand on the bed,
// but what the fill prints nothing of holds nothing, see organic_roof_silent().
// A branch that stands all in the gap, as in a hole of the model narrower than twice the gap, is out of that reach:
// cut, it would start in the air once the reach has crossed the gap, or leave a contact lower down with nothing under
// it. It is kept, going down from there to what it stands on, and its foot prints in the gap, see feet_in_gap.
Polygons organic_keep_off_first_layer_gap(SupportGeneratorLayersPtr &bodies,
    const std::vector<SupportGeneratorLayersPtr> &roof_layers, std::vector<Polygons> &roofs, const Polygons &rims,
    const Polygons &first_model, const coord_t gap, const coord_t line_width, const coord_t rate,
    const coord_t roof_line_width, const coord_t layer_height, const coord_t roof_loop_clip, const bool roof_lines)
{
    assert(bodies.size() == roof_layers.size() && bodies.size() == roofs.size());
    if (bodies.empty() || first_model.empty() || gap <= 0 || rate <= 0)
        return {};
    const float half = 0.5f * float(line_width);
    const Polygons    trimming   = organic_first_layer_trimming(first_model, gap);
    Polygons          ring       = diff(trimming, first_model);
    const BoundingBox box        = get_extents(ring).inflated(rate + 2 * line_width);
    const size_t      num_layers = std::min(bodies.size(), organic_layers_off_first_layer_gap(gap, rate));
    SupportGeneratorLayer *first = bodies.front() != nullptr && bodies.front()->bottom_z < EPSILON ?
        bodies.front() : nullptr;
    std::vector<Polygons> bodies_near(num_layers), roofs_near(num_layers);
    for (size_t i = 0; i < num_layers; ++ i) {
        if (bodies[i] != nullptr)
            bodies_near[i] = ClipperUtils::clip_clipper_polygons_with_subject_bbox(bodies[i]->polygons, box);
        roofs_near[i] = ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[i], box);
    }
    if (const Polygons silent = organic_roof_silent(roofs.front(), line_width, roof_line_width, layer_height,
            roof_loop_clip, roof_lines); ! silent.empty())
        roofs_near.front() = diff(roofs_near.front(), offset(silent, float(SCALED_EPSILON)));
    append(roofs_near.front(), rims);
    const auto reach = [rate](const Polygons &polygons) {
        return offset(polygons, float(rate), jtRound, scaled<double>(0.005));
    };
    const auto a_line_wide = [half](const Polygons &polygons) { return ! opening(polygons, half).empty(); };
    // What of the branches keeps to the gap, by layer.
    std::vector<Polygons> kept(num_layers);
    // The bodies of the first layer cut by the gap foot by foot, but for what keeps to it. A foot the gap leaves
    // nothing of a line wide stays whole, whatever of it keeps to the gap, as the branches on it count on all of it:
    // where it is no line wide itself, generate_raft_base() may still grow it out of the gap.
    const auto cut_feet = [&](const Polygons &feet) {
        const Polygons cut = kept.front().empty() ? trimming : diff(trimming, kept.front());
        Polygons       out;
        for (ExPolygon &foot : union_ex(feet)) {
            Polygons shape = to_polygons(std::move(foot));
            if (a_line_wide(diff_clipped(shape, trimming)))
                shape = diff_clipped(shape, cut);
            append(out, std::move(shape));
        }
        return out;
    };
    // What of the gap the support of each layer does not reach over, which is cut out of the layer.
    std::vector<Polygons> out(num_layers);
    const auto            find_unreached = [&]() {
        Polygons below = opening(first != nullptr ? cut_feet(bodies_near.front()) : bodies_near.front(), half);
        append(below, roofs_near.front());
        for (size_t i = 1; i < num_layers; ++ i) {
            out[i] = diff(ring, reach(below));
            if (out[i].empty()) {
                std::fill(out.begin() + i, out.end(), Polygons());
                break;
            }
            if (! kept[i].empty())
                out[i] = diff(out[i], kept[i]);
            below = opening(diff(bodies_near[i], out[i]), half);
            append(below, diff(roofs_near[i], out[i]));
        }
    };
    find_unreached();
    // Going down, the islands cut whole, and what is still out of reach on the last layer cut, with what they stand on.
    bool any_kept = false;
    for (size_t i = num_layers; i -- > 1;) {
        const bool goes_on = i + 1 < num_layers && ! kept[i + 1].empty();
        if (out[i].empty() && ! goes_on)
            continue;
        Polygons layer = bodies_near[i];
        append(layer, roofs_near[i]);
        layer = union_(layer);
        // What is kept above lies a reach from what holds the rest of its layer. By the arcs of that reach it touches
        // the branches there by hairs, which would keep those in the gap down to their feet.
        if (goes_on)
            for (ExPolygon &part : intersection_ex(layer, reach(kept[i + 1])))
                if (! offset(part, - scaled<float>(0.005)).empty())
                    append(kept[i], to_polygons(std::move(part)));
        for (ExPolygon &island : union_ex(intersection(layer, out[i]).empty() ? Polygons() : layer)) {
            Polygons shape = to_polygons(std::move(island));
            if (Polygons cut = intersection(shape, out[i]); a_line_wide(cut)) {
                if (! a_line_wide(diff(shape, out[i])))
                    append(kept[i], std::move(shape));
                else if (i + 1 == num_layers)
                    append(kept[i], opening(cut, half));
            }
        }
        if (! kept[i].empty()) {
            kept[i]  = union_(kept[i]);
            any_kept = true;
        }
    }
    if (any_kept) {
        if (first != nullptr && num_layers > 1 && ! kept[1].empty())
            kept.front() = intersection(bodies_near.front(), reach(kept[1]));
        find_unreached();
    }
    if (first != nullptr) {
        first->polygons = cut_feet(first->polygons);
        // Where a foot kept in the gap is no line wide, it prints no line there.
        first->feet_in_gap = opening(intersection(first->polygons, trimming), half);
        if (! first->feet_in_gap.empty())
            ring = diff(ring, first->feet_in_gap);
    }
    for (size_t i = 1; i < num_layers; ++ i) {
        if (out[i].empty())
            continue;
        const BoundingBox where = get_extents(out[i]);
        const auto        cut   = [&out, &where, i](Polygons &polygons) {
            if (get_extents(polygons).overlap(where))
                polygons = diff(polygons, out[i]);
        };
        for (SupportGeneratorLayer *roof : roof_layers[i])
            cut(roof->polygons);
        cut(roofs[i]);
        if (SupportGeneratorLayer *layer = bodies[i]; layer != nullptr)
            cut(layer->polygons);
    }
    return ring;
}

// What of hollow bodies the walls go round, see organic_body_middles(): the parts at least two lines wide, and of a
// body narrower all over what is at least a line wide. The mitred opening restores a sharp corner cut off the body to
// its point, out of the body, which is left out.
static Polygons organic_walled(const Polygons &bodies, const coord_t line_width)
{
    const ExPolygons      islands = union_ex(bodies);
    std::vector<Polygons> walled(islands.size());
    tbb::parallel_for(size_t(0), islands.size(), [&](const size_t i) {
        const Polygons shape = to_polygons(islands[i]);
        Polygons       wide  = opening(shape, float(line_width));
        if (wide.empty())
            wide = opening(shape, 0.5f * float(line_width));
        walled[i] = intersection(wide, shape);
    });
    Polygons out;
    for (Polygons &part : walled)
        append(out, std::move(part));
    return out;
}

// What of a body kept whole going down to add to the trunks of a layer, see organic_keep_merged_bodies_whole().
// Narrowing by the branch angle, the body may lag behind the top of a trunk that recedes faster going down, a corner of
// it standing out of the trunk narrower than two lines: the walls of the layer do not go round it, and a bead along its
// middle hangs over little or nothing of the layer below. Of the parts of the body standing out of a trunk they touch,
// what the walls would not go round, see organic_walled(), is not added; its sharp corners wide enough stay, which a
// round opening would cut. Each piece of it thicker than a hundredth of a millimetre goes whole and a hair more, as the
// opening there leaves no sliver. A part touching no trunk is added as it is, to be kept as it stands on the layer
// below.
static Polygons organic_whole_added(const Polygons &whole, const Polygons &trunks, const coord_t line_width)
{
    if (whole.empty())
        return whole;
    // The opening of a part reads the layer up to six lines from it, as a mitred corner reaches three times a line out
    // when the layer shrinks and again when it grows back: the boxes the layer is cut at lie that far out.
    const Polygons near = ClipperUtils::clip_clipper_polygons_with_subject_bbox(trunks,
        get_extents(whole).inflated(6 * line_width));
    NearPolygons touched;
    touched.append(near);
    touched.grow = float(SCALED_EPSILON);
    Polygons out;
    for (ExPolygon &piece : diff_ex(whole, near))
        if (Polygons shape = to_polygons(std::move(piece)); touched.touch(shape))
            append(out, std::move(shape));
    if (out.empty())
        return whole;
    const BoundingBox around = get_extents(out).inflated(6 * line_width);
    Polygons          layer  = ClipperUtils::clip_clipper_polygons_with_subject_bbox(near, around);
    append(layer, ClipperUtils::clip_clipper_polygons_with_subject_bbox(whole, around));
    Polygons thin;
    for (ExPolygon &cut : diff_ex(out, organic_walled(layer, line_width)))
        if (! offset(cut, - float(scaled<double>(0.005))).empty())
            append(thin, offset(cut, float(SCALED_EPSILON)));
    return thin.empty() ? whole : diff(whole, thin);
}

// Branches merging going up into a body and splitting again going down, trees whose tops merge while their trunks stand
// apart, leave the walls of the trunks below the body, and with a hollow base the gaps between them open, where the
// body above prints walls of its own; trees inside the body would stand on the trunks. So a body that splits going down
// is kept whole below, the trunks going inside it, narrowing by the branch angle into them rather than going straight
// down, which would stand the trees up as pillars; a gap between the trunks opens from its mouth as the body narrows.
// It keeps away from the model on its layer and below it, which the body stands beside rather than on. Where the trunks
// lean apart going down faster than the body narrows, the body would end in the air between them: a part of it that
// touches no trunk of its layer is not kept where it stands on nothing below, at its end above the bed, nor what stands
// on that alone, up to where it touches the trunks. Where it stands out of a trunk in a strip narrower than two lines,
// it is not kept, though a corner of 39 degrees or more may be, see organic_whole_added(). Going up, what is kept
// grows out of what the walls of the layer below go round, by the branch angle, as the branches lean: a corner the
// walls turn into at once would hang over nothing, and one growing by the half a line a bead is held for would curl up.
// OrganicWholeBodies finds what is kept going down, and organic_ground_whole_body() leaves out of it on a layer, going
// up from the lowest, what stands on nothing.
OrganicWholeBodies::OrganicWholeBodies(const SupportGeneratorLayersPtr &bodies, const coord_t move,
    const coord_t line_width, const std::function<void()> &throw_on_cancel)
    : m_bodies(bodies), m_move(move), m_line_width(line_width), m_throw_on_cancel(throw_on_cancel)
{
}

void OrganicWholeBodies::start(const std::vector<Polygons> &model, const Polygons &first_model, const coord_t gap,
    const coord_t rate)
{
    assert(m_bodies.size() == model.size());
    const bool off_gap = ! first_model.empty() && gap > 0 && rate > 0;
    added.assign(m_bodies.size(), Polygons());
    trunks_of.assign(m_bodies.size(), Polygons());
    m_whole.clear();
    m_known.reset();
    m_reached = m_bodies.empty() ? 0 : m_bodies.size() - 1;
    m_waiting = off_gap ? organic_layers_off_first_layer_gap(gap, rate) : 0;
    m_model_below.assign(model.size(), Polygons());
    for (size_t i = 0; i < model.size(); ++ i) {
        if (m_throw_on_cancel)
            m_throw_on_cancel();
        if (i > 0)
            m_model_below[i] = union_(m_model_below[i - 1], model[i]);
        else {
            m_model_below[i] = model[i];
            if (off_gap)
                append(m_model_below[i], diff(organic_first_layer_trimming(first_model, gap), first_model));
        }
    }
}

void OrganicWholeBodies::go_down_to(const size_t layer_idx)
{
    for (; m_reached > std::max(layer_idx, m_waiting); -- m_reached)
        keep_whole(m_reached - 1);
}

void OrganicWholeBodies::finish(const std::vector<Polygons> &model)
{
    // Each layer keeps away from the model of the first one, so where that is another, all of them start again from the
    // bodies as they were.
    if (m_model_below.empty() || m_model_below.front() != model.front()) {
        for (size_t i = 0; i < trunks_of.size(); ++ i)
            if (! trunks_of[i].empty() || ! added[i].empty())
                m_bodies[i]->polygons = std::move(trunks_of[i]);
        start(model);
    }
    m_waiting = 0;
    go_down_to(0);
    m_model_below = {};
    // The lowest layer of bodies stands on the bed or the raft.
    lowest = size_t(std::find_if(m_bodies.begin(), m_bodies.end(),
        [](const SupportGeneratorLayer *layer) { return layer != nullptr; }) - m_bodies.begin());
}

void OrganicWholeBodies::keep_whole(const size_t layer_idx)
{
    const auto islands_of = [](const Polygons &polygons) {
        Islands found;
        for (ExPolygon &island : union_ex(polygons)) {
            found.boxes.emplace_back(get_extents(island.contour));
            found.shapes.emplace_back(to_polygons(std::move(island)));
        }
        return found;
    };
    if (m_throw_on_cancel)
        m_throw_on_cancel();
    const SupportGeneratorLayer *layer      = m_bodies[layer_idx + 1];
    SupportGeneratorLayer       *below      = m_bodies[layer_idx];
    std::optional<Islands>       from_below = std::exchange(m_known, std::nullopt);
    if (layer == nullptr || below == nullptr || std::abs(layer->bottom_z - below->print_z) > EPSILON) {
        m_whole.clear();
        return;
    }
    // Both stay empty where a loop in parallel around all this is stopped, which stops the loops here too.
    Islands parts, islands;
    if (from_below)
        islands = std::move(*from_below);
    tbb::parallel_invoke([&] { parts = islands_of(below->polygons); },
        [&] {
            if (! from_below)
                islands = islands_of(layer->polygons);
        });
    std::vector<Polygons> &shapes = islands.shapes;
    std::vector<char>      split(shapes.size(), 0);
    tbb::parallel_for(size_t(0), shapes.size(), [&](const size_t i) {
        size_t on = 0;
        for (size_t k = 0; k < parts.shapes.size(); ++ k)
            if (parts.boxes[k].overlap(islands.boxes[i]) && ! intersection(shapes[i], parts.shapes[k]).empty() &&
                ++ on > 1) {
                split[i] = 1;
                break;
            }
    });
    for (size_t i = 0; i < shapes.size(); ++ i)
        if (split[i])
            append(m_whole, std::move(shapes[i]));
    if (m_whole.empty()) {
        m_known = std::move(parts);
        return;
    }
    m_whole              = diff(offset(union_(m_whole), - float(m_move)), m_model_below[layer_idx]);
    trunks_of[layer_idx] = below->polygons;
    added[layer_idx]     = organic_whole_added(m_whole, below->polygons, m_line_width);
    below->polygons      = union_(below->polygons, added[layer_idx]);
}

// A part kept whole on layer i that touches no trunk of its layer and stands on nothing of the layer below, the end of
// a body narrowing in the air between trunks leaning apart, is not kept, and so in turn what stood on it alone. On the
// bed the first layer grows by its expansion, kept off the model and the gap round it, and holds what lies over it as
// it grows.
static void organic_ground_whole_body(OrganicWholeBodies &kept, const SupportGeneratorLayersPtr &bodies,
    const std::vector<Polygons> &model, const coord_t move, const coord_t line_width,
    const coord_t first_layer_expansion, const size_t i)
{
    Polygons &added = kept.added[i];
    if (i <= kept.lowest || added.empty())
        return;
    SupportGeneratorLayer       *layer = bodies[i];
    const SupportGeneratorLayer *below = bodies[i - 1];
    const bool                   on    = below != nullptr && std::abs(layer->bottom_z - below->print_z) <= EPSILON;
    const bool                   grown = on && below->bottom_z < EPSILON && first_layer_expansion > 0;
    NearPolygons                 trunks, under;
    trunks.append(kept.trunks_of[i]);
    if (on)
        under.append(grown ?
            diff(offset(below->polygons, float(first_layer_expansion), jtRound, scaled<double>(0.005)), model[i - 1]) :
            below->polygons);
    if (on) {
        const Polygons walled = grown ? under.polygons : organic_walled(
            ClipperUtils::clip_clipper_polygons_with_subject_bbox(below->polygons,
                get_extents(added).inflated(6 * line_width)), line_width);
        // Mitred, as the bodies narrow, for the corners of 39 degrees or more to keep up with them. One cut off on the
        // layer below grows blunt, by the move a layer, and may not come out to its point before the merge.
        added = intersection(added, offset(walled, float(move) + float(SCALED_EPSILON)));
    }
    Polygons dropped;
    for (ExPolygon &part : union_ex(added))
        if (Polygons shape = to_polygons(std::move(part)); ! trunks.touch(shape) && ! under.touch(shape))
            append(dropped, std::move(shape));
    if (! dropped.empty())
        added = diff(added, dropped);
    layer->polygons = union_(kept.trunks_of[i], added);
}

void organic_keep_merged_bodies_whole(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &model,
    const coord_t move, const coord_t line_width, const coord_t first_layer_expansion,
    const std::function<void()> &throw_on_cancel)
{
    OrganicWholeBodies kept(bodies, move, line_width, throw_on_cancel);
    kept.finish(model);
    for (size_t i = kept.lowest + 1; i < bodies.size(); ++ i) {
        if (throw_on_cancel)
            throw_on_cancel();
        organic_ground_whole_body(kept, bodies, model, move, line_width, first_layer_expansion, i);
    }
}

// What of a layer an opening by delta keeps, which prints a bead at least twice delta wide. Shrunk with mitred joins,
// an outline doubling back over a few micrometres stretches the offset of the short edge up to three times delta past
// its turn, and grown back, what that cuts off comes out of the layer as a spike beside the turn. Shrunk with square
// joins instead, an edge runs on by delta at most, and grown back, that opening has a smaller spike there, if any: what
// of the opening lies out of both the layer and the square one is cut off, as is a corner the opening squares out of
// the layer beside such a turn, which prints no more than a spike. Each piece wider than two micrometres goes whole and
// a hair more, so that the cut leaves no sliver along the edges of the opening it follows. Most often nothing does, and
// the opening is kept as it is.
static Polygons organic_printed(const Polygons &layer, const float delta)
{
    Polygons opened, held, wider;
    tbb::parallel_invoke([&] { opened = opening(layer, delta); },
        [&] { held = offset(offset(layer, - delta, jtSquare), delta); },
        [&] { wider = offset(layer, float(SCALED_EPSILON)); });
    append(held, std::move(wider));
    Polygons spikes;
    for (ExPolygon &piece : diff_ex(opened, held))
        if (! offset(piece, - float(scaled<double>(0.001))).empty())
            append(spikes, offset(piece, float(SCALED_EPSILON)));
    if (spikes.empty())
        return opened;
    return diff(opened, spikes);
}

// Of the parts of a hollow body standing on the layer below, as the limit of their growth left them out of standing, a
// crack narrower than a line most of which lies within half a line of what the limit cut off: a branch joining the
// body at an angle leaves one between them, and the cut of what of it is out of reach leaves its inner end, with a
// sliver of the branch at most beside it. The walls turn into it and round its end over the hollow inside below, where
// a tree grows to hold them. Where most of it lies over what the layer below prints as well, it is closed, off the
// model and the roofs of the layer, and so is a crack over one closed on the layer below, closed_below, wherever it
// lies: the branch goes on up within reach of the closed one, uncut, leaning out over the side of the body below, and
// would turn the walls into the crack a layer higher. closed is set to what the layer closes. A crack the cut comes
// near at an end at most is left as it is, as a notch between branches splitting going up, a hair of one cut off at
// most: closed, it would print as a bridge whose hollow inside the walls of the gap would stand over once it opens.
// Nor is a gap between two parts that print a bead closed, nor a crack beside no part printing one.
static Polygons organic_close_cracks(Polygons parts, const Polygons &standing, const Polygons &footing,
    const Polygons &closed_below, const Polygons &model, const Polygons &roofs, const coord_t line_width,
    Polygons &closed)
{
    closed.clear();
    const float  hair = float(scaled<double>(0.001));
    const float  half = 0.5f * float(line_width);
    NearPolygons cut, below;
    cut.grow = below.grow = half;
    if (area(standing) - area(parts) > sqr(double(hair)))
        cut.append(opening(diff(standing, parts), hair));
    below.append(closed_below);
    if (cut.polygons.empty() && below.polygons.empty())
        return parts;
    const ExPolygons whole = union_ex(parts);
    Polygons         near;
    for (const ExPolygon &body : whole) {
        Polygons shape = to_polygons(body);
        if (cut.touch(shape) || below.touch(shape))
            append(near, std::move(shape));
    }
    if (near.empty())
        return parts;
    const BoundingBox box  = get_extents(near).inflated(line_width);
    Polygons          fill = diff(closing(near, half), organic_outlines_into_box(parts, box));
    Polygons          off  = organic_outlines_into_box(model, box);
    append(off, organic_outlines_into_box(roofs, box));
    if (! off.empty())
        fill = diff(fill, off);
    const Polygons        beside = cut.polygons.empty() ? Polygons() : offset(cut.polygons, half);
    std::vector<Polygons> cracks;
    for (ExPolygon &piece : union_ex(fill)) {
        if (offset(piece, - hair).empty())
            continue;
        Polygons          shape  = to_polygons(std::move(piece));
        const BoundingBox around = get_extents(shape);
        const double      size   = area(shape);
        if ((2. * area(intersection(shape, organic_outlines_into_box(beside, around))) >= size &&
                2. * area(intersection(shape, organic_outlines_into_box(footing, around))) >= size) ||
            ! offset(intersection(shape, organic_outlines_into_box(closed_below, around)), - hair).empty())
            cracks.emplace_back(std::move(shape));
    }
    // The sides of a crack that print a bead, half a line wide somewhere: a sliver of a cut left in it is none.
    std::vector<int> bead(whole.size(), -1);
    for (const Polygons &crack : cracks) {
        const BoundingBox around  = get_extents(crack).inflated(2 * SCALED_EPSILON);
        Polygons          grown   = offset(crack, float(2 * SCALED_EPSILON));
        size_t            touched = 0;
        for (size_t k = 0; k < whole.size() && touched < 2; ++ k) {
            if (! get_extents(whole[k].contour).overlap(around) ||
                intersection(grown, organic_outlines_into_box(to_polygons(whole[k]), around)).empty())
                continue;
            if (bead[k] < 0)
                bead[k] = offset(whole[k], - 0.25f * float(line_width)).empty() ? 0 : 1;
            touched += size_t(bead[k]);
        }
        if (touched == 1)
            append(closed, std::move(grown));
    }
    return closed.empty() ? parts : union_(parts, closed);
}

// A wall prints over the wall below it by half a line at most, as a wall leaning more curls up at fine layers, and a
// branch leans by TreeSupportSettings::branch_lean(). The bodies keep their distance from the model on each layer
// alone, so where the model narrows going up, a body would move into the room it leaves at once, by any distance, its
// walls standing on nothing over the model or the gap around it. Going up, each body standing on the layer below keeps
// within a step of what it stands on there, which the walls then reach a step a layer. A part of a body narrower than a
// line prints no wall, a bead along its middle at most, see organic_body_middles(), which a body standing on it reaches
// from only as told at limit below. Half a 0.22 mm line a layer is 80 degrees from the vertical at 0.02 mm layers,
// where walls so stacked lean out over nothing: over the room the model leaves, where the support may not rest on it, a
// body widens only by lean, as far as the branches lean: by less, a leaning branch would lose the leading side of its
// body layer by layer. Elsewhere it keeps half a line, as the branches of a tree splitting going up move apart by more
// than that, and cut, would leave their tops in the air. Where the support may rest on the model, a body stands on the
// model under it, see organic_model_under(), where model_under gives it: the model of the collision holds the gaps
// around the model and the support blockers, which hold nothing up. Where it may not rest on the model, a part over the
// room it leaves touching neither the layer below nor its roofs stands on nothing, as the bottom of a branch the model
// cut short does, and so does all that stands on it alone up to where it joins a body standing on something. That is
// dropped, as the paths would leave it out layer by layer up to there, see remove_floating_support_crumbs(), and print
// the layer that joins it over nothing. A column of such parts holding a roof of its own, or the model over it with no
// interface between, or with a top a roof beside it widens to, or going on up past the layers checked, is kept. In a
// hollow body standing on the layer below, a crack narrower than a line, most of it beside what the limit cut off and
// over what the layer below prints, is closed up to where it ends going up, see organic_close_cracks().
void organic_limit_body_growth(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, const bool on_model, const coord_t line_width, const coord_t move,
    const bool hollow, const std::vector<Polygons> &model_near, const std::function<void()> &throw_on_cancel,
    const std::function<Polygons(size_t, const BoundingBox &)> &model_under, const std::function<void(size_t)> &before,
    const std::function<void(size_t)> &after, const std::function<coord_t(size_t)> &lean)
{
    assert(bodies.size() == roofs.size() && bodies.size() == model.size());
    assert(model_near.empty() || model_near.size() == model.size());
    const coord_t step = std::max(line_width / 2, move);
    // The parts standing on nothing, by layer going up, and the column of them each lies in.
    struct Floating
    {
        size_t      layer;
        Polygons    shape;
        BoundingBox box;
        size_t      column;
    };
    std::vector<Floating> floating;
    // The layers as they were, from the first that had a part standing on nothing, to limit them again.
    std::vector<Polygons> original(bodies.size());
    size_t                first_original = bodies.size();
    // What each layer of a hollow body closes of its cracks, see organic_close_cracks().
    std::vector<Polygons> closed(bodies.size());
    // Going up from layer start, the layer below limited, those standing on nothing of it under: the parts standing on
    // nothing are taken out and listed, but those overlapping kept, which stay to be support as any other.
    const auto limit_layers = [&](const size_t start, Polygons floating_under, const std::vector<Polygons> *kept) {
        // The model of the layers below, the room it leaves going up.
        Polygons shadow;
        if (! on_model)
            for (size_t i = 0; i + 1 < start; ++ i)
                if (! model[i].empty())
                    shadow = union_(shadow, model[i]);
        const auto limit_layer = [&](const size_t i) {
            if (throw_on_cancel)
                throw_on_cancel();
            closed[i].clear();
            if (! on_model && ! model[i - 1].empty())
                shadow = union_(shadow, model[i - 1]);
            SupportGeneratorLayer       *layer = bodies[i];
            const SupportGeneratorLayer *below = bodies[i - 1];
            Polygons                     under_floating = std::move(floating_under);
            floating_under.clear();
            if (layer == nullptr || below == nullptr || std::abs(layer->bottom_z - below->print_z) > EPSILON)
                return;
            if (kept == nullptr && first_original != bodies.size())
                original[i] = layer->polygons;
            Polygons   footing;
            ExPolygons islands;
            tbb::parallel_invoke(
                [&] {
                    footing = organic_printed(below->polygons, 0.5f * float(line_width));
                    append(footing, roofs[i - 1]);
                },
                [&] { islands = union_ex(layer->polygons); });
            if (on_model && ! model_under)
                append(footing, model[i - 1]);
            Polygons ground = union_(footing);
            // How far the ground reaches a step up.
            const auto              step_out = [step](const Polygons &from) {
                return offset(from, float(step), jtRound, scaled<double>(0.005));
            };
            std::optional<Polygons> ground_reach;
            // The model under a layer takes time to find: only where a body leans out farther than the step over the
            // rest is it asked for.
            if (on_model && model_under) {
                ground_reach = step_out(ground);
                if (! diff(layer->polygons, *ground_reach).empty())
                    if (Polygons under = model_under(i - 1,
                            get_extents(layer->polygons).inflated(step + SCALED_EPSILON)); ! under.empty()) {
                        append(footing, std::move(under));
                        ground = union_(footing);
                        ground_reach.reset();
                    }
            }
            NearPolygons near;
            near.append(std::move(ground));
            // How far a body of this layer widens over the room the model leaves.
            const coord_t room_step = lean ? std::max(lean(i), move) : move;
            // Round: a mitered corner would reach out by up to three steps. A body standing on a column kept, or on a
            // part standing on nothing and a strip, reaches from what of the layer below prints a bead as well: a strip
            // at least half a line wide in a hollow body, see organic_body_middles(), which the footing leaves out with
            // what prints no wall, and nothing more in a filled one, whose fill keeps half a line in from its outline.
            const auto limit = [&](const Polygons &parts, const bool strips) {
                const bool     wider = strips && hollow;
                const Polygons from  = wider ?
                    union_(near.polygons, organic_printed(below->polygons, 0.25f * float(line_width))) : near.polygons;
                const Polygons over = room_step < step ?
                    ClipperUtils::clip_clipper_polygons_with_subject_bbox(shadow, get_extents(parts)) : Polygons();
                Polygons       reach, too_far;
                tbb::parallel_invoke([&] { reach = ground_reach && ! wider ? *ground_reach : step_out(from); },
                    [&] {
                        if (! over.empty())
                            too_far = diff(over, offset(from, float(room_step), jtRound, scaled<double>(0.005)));
                    });
                return intersection(parts, over.empty() ? reach : diff(reach, too_far));
            };
            std::optional<NearPolygons> under, over_floating, keep;
            std::optional<Polygons>     room;
            Polygons                    standing, apart;
            const size_t                first   = floating.size();
            bool                        changed = false;
            std::vector<Polygons>       shapes(islands.size());
            std::vector<char>           stands(islands.size(), 0);
            tbb::parallel_for(size_t(0), islands.size(), [&](const size_t k) {
                shapes[k] = to_polygons(std::move(islands[k]));
                stands[k] = near.touch(shapes[k]);
            });
            for (size_t body = 0; body < shapes.size(); ++ body) {
                Polygons &shape = shapes[body];
                if (stands[body]) {
                    append(standing, std::move(shape));
                    continue;
                }
                if (! shadow.empty()) {
                    if (! under) {
                        under.emplace();
                        Polygons all = below->polygons;
                        append(all, roofs[i - 1]);
                        under->append(union_(all));
                        room = ClipperUtils::clip_clipper_polygons_with_subject_bbox(shadow,
                            get_extents(layer->polygons));
                        over_floating.emplace();
                        over_floating->append(union_(under_floating));
                        keep.emplace();
                        if (kept != nullptr)
                            keep->append((*kept)[i]);
                    }
                    // Over the room the model leaves, or over a part standing on nothing.
                    const auto over_room = [&]() {
                        const Polygons near_room = ClipperUtils::clip_clipper_polygons_with_subject_bbox(*room,
                            get_extents(shape));
                        return ! intersection(shape, near_room).empty();
                    };
                    if (! under->touch(shape) && ! keep->touch(shape) && (over_floating->touch(shape) || over_room())) {
                        if (first_original == bodies.size()) {
                            first_original = i;
                            original[i]    = layer->polygons;
                        }
                        const BoundingBox box = get_extents(shape);
                        floating.push_back({ i, std::move(shape), box, floating.size() });
                        continue;
                    }
                    // Over a part standing on nothing and what prints no wall, as a strip, it keeps within reach of
                    // that, as it did of both when the part was there.
                    if (over_floating->touch(shape) && ! keep->touch(shape)) {
                        shape   = limit(shape, true);
                        changed = true;
                    }
                }
                append(apart, std::move(shape));
            }
            for (size_t k = first; k < floating.size(); ++ k)
                append(floating_under, floating[k].shape);
            if (standing.empty()) {
                if (changed || floating.size() > first)
                    layer->polygons = std::move(apart);
                return;
            }
            Polygons limited;
            if (kept != nullptr && ! (*kept)[i - 1].empty()) {
                NearPolygons on_kept;
                on_kept.append((*kept)[i - 1]);
                Polygons by_kept, others;
                for (ExPolygon &part : union_ex(standing)) {
                    Polygons shape = to_polygons(std::move(part));
                    append(on_kept.touch(shape) ? by_kept : others, std::move(shape));
                }
                limited = others.empty() ? Polygons() : limit(others, false);
                if (! by_kept.empty())
                    append(limited, limit(by_kept, true));
            } else
                limited = limit(standing, false);
            if (hollow)
                limited = organic_close_cracks(std::move(limited), standing, near.polygons, closed[i - 1], model[i],
                    roofs[i], line_width, closed[i]);
            append(limited, std::move(apart));
            layer->polygons = std::move(limited);
        };
        // Limiting a layer reads the layer below it only, so meanwhile the layer after the next may be made ready, and
        // what follows the limit may go on with the layer two below, unless the layers from the first original up are
        // limited again, reading the one below that as it is.
        for (size_t i = start; i < bodies.size(); ++ i)
            if (kept != nullptr)
                limit_layer(i);
            else {
                const bool done = after && i > 2 && i - 1 < first_original;
                tbb::parallel_invoke([&] { limit_layer(i); },
                    [&] {
                        if (before && i + 2 < bodies.size())
                            before(i + 2);
                    },
                    [&] {
                        if (done)
                            after(i - 2);
                    });
            }
    };
    if (before)
        for (size_t i = 1; i < std::min<size_t>(3, bodies.size()); ++ i)
            before(i);
    limit_layers(1, Polygons(), nullptr);
    if (floating.empty())
        return;
    // The parts on consecutive layers overlapping each other lie in one column, which holds the roofs and the model
    // over any part of it, as the paths keep an island holding a contact, see unused_appendage in
    // remove_floating_support_crumbs(), and a roof beside a part with nothing over it which the top of a body widens
    // to: half a line and a step under it, see organic_widen_bodies_under_roofs(). Over the top layer of a stack of
    // bodies the model is not known.
    const auto column_of = [&floating](size_t k) {
        while (floating[k].column != k)
            k = floating[k].column = floating[floating[k].column].column;
        return k;
    };
    std::vector<bool> covered(floating.size(), false);
    for (size_t a = 0, next = 0; a < floating.size(); ++ a) {
        while (next < floating.size() && floating[next].layer <= floating[a].layer)
            ++ next;
        for (size_t b = next; b < floating.size() && floating[b].layer == floating[a].layer + 1; ++ b)
            if (floating[a].box.overlap(floating[b].box) &&
                ! intersection(floating[a].shape, floating[b].shape).empty()) {
                floating[column_of(b)].column = column_of(a);
                covered[a]                    = true;
            }
    }
    std::vector<bool> holds(floating.size(), false);
    for (size_t k = 0; k < floating.size(); ++ k) {
        const Floating &part   = floating[k];
        const size_t    column = column_of(k);
        if (holds[column])
            continue;
        const size_t                 above = part.layer + 1;
        const SupportGeneratorLayer *next  = above < bodies.size() ? bodies[above] : nullptr;
        if (next == nullptr || std::abs(next->bottom_z - bodies[part.layer]->print_z) > EPSILON) {
            holds[column] = true;
            continue;
        }
        const auto     over_part = [&part](const Polygons &over) {
            const Polygons near_part = ClipperUtils::clip_clipper_polygons_with_subject_bbox(over, part.box);
            return ! intersection(part.shape, near_part).empty();
        };
        const float    half  = 0.5f * float(line_width);
        const float    widen = std::max(std::min(half, float(move)), 5.f * half / 128.f) + half;
        const Polygons roof  = ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[above],
            part.box.inflated(coord_t(widen) + SCALED_EPSILON));
        // The model over a part is what it holds, but where the part lies in the model of its own layer with the gaps
        // round it, where the model it meets going up is the wall the gap goes round. The branches keep the least gap
        // from the model, and a part may lie in the wider gap of a wall under a ledge of it, which comes out over the
        // least gap below by more than a step: a wall leaning out by less goes up as the walls of the bodies do.
        const auto model_over = [&]() {
            const BoundingBox box     = part.box.inflated(SCALED_EPSILON);
            const Polygons    outside = diff(part.shape, ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                model[part.layer], box));
            if (! outside.empty() && ! intersection(outside,
                    ClipperUtils::clip_clipper_polygons_with_subject_bbox(model[above], box)).empty())
                return true;
            if (model_near.empty())
                return false;
            const Polygons over  = ClipperUtils::clip_clipper_polygons_with_subject_bbox(model_near[above], box);
            const Polygons below = offset(ClipperUtils::clip_clipper_polygons_with_subject_bbox(model_near[part.layer],
                box.inflated(step)), float(step));
            return ! intersection(part.shape, diff(over, below)).empty();
        };
        // A roof beside the top of a column is held where the top widens to it: no body lies over that end of it, as
        // the layer above was before the reach of what it stands on cut it, a body over a spur of it narrower than
        // half a line or over its far end not joining it there.
        const auto widens_to_roof = [&]() {
            if (covered[k] || roof.empty())
                return false;
            const Polygons end = intersection(opening(part.shape, 0.25f * float(line_width)), offset(roof, widen));
            if (end.empty())
                return false;
            const Polygons &over_it = original[above].empty() ? next->polygons : original[above];
            return intersection(end, ClipperUtils::clip_clipper_polygons_with_subject_bbox(over_it,
                get_extents(end))).empty();
        };
        if (over_part(roofs[above]) || model_over() || widens_to_roof())
            holds[column] = true;
    }
    // The columns kept are support as any other: from the lowest layer of them up, the layers are limited again as they
    // were, keeping them, so that a body standing on them or joining them keeps within reach of them, and those of the
    // others below them are taken out again.
    std::vector<Polygons> kept(bodies.size());
    size_t                lowest = bodies.size();
    for (size_t k = 0; k < floating.size(); ++ k)
        if (holds[column_of(k)]) {
            lowest = std::min(lowest, floating[k].layer);
            append(kept[floating[k].layer], std::move(floating[k].shape));
        }
    if (lowest == bodies.size())
        return;
    assert(first_original <= lowest);
    Polygons floating_under;
    for (const Floating &part : floating)
        if (part.layer + 1 == lowest)
            append(floating_under, part.shape);
    for (size_t i = lowest; i < bodies.size(); ++ i)
        if (bodies[i] != nullptr && ! original[i].empty())
            bodies[i]->polygons = std::move(original[i]);
    floating.clear();
    limit_layers(lowest, std::move(floating_under), &kept);
}

// A hollow body is walls only, and a wall going in by more than half a line prints over its inside. Where branches split
// going up, the walls between them would start over the inside of the trunk, and where a body narrows, over the inside of
// the body below. So going up, a hollow body that goes on over a body below keeps all of it but a band of step along its
// outline: a gap between branches opens from its mouth, a step a layer, and a body narrows a step a layer, but where the
// model or a roof of its own layer comes in, which the body keeps away from or which stands for it. A body ending with
// nothing over its inside would leave it open from above, a tree cut short: it goes on up as well, narrowing by the step
// a layer, as a dome of its walls, which ends where no inside is left between them, no part of it wider than one and a
// half lines. So does a hole in it clear of the model, the roofs and the other bodies, a gap where branches merged
// round it, which would show from above as a tube: the dome closes over it as over the inside. A hole round any of them
// stays: a dome over it would start its walls over nothing, round the model or cut off from the body.
//
// Layer i only, those below it done.
static void organic_limit_shrink_of_layer(const SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, const coord_t step, const coord_t line_width, const size_t i)
{
    SupportGeneratorLayer       *layer = bodies[i];
    const SupportGeneratorLayer *below = bodies[i - 1];
    if (layer == nullptr || below == nullptr || std::abs(layer->bottom_z - below->print_z) > EPSILON)
        return;
    const Polygons        blocked = union_(model[i], roofs[i]);
    ExPolygons            parts   = union_ex(offset(below->polygons, - float(step)));
    NearPolygons          bodies_near;
    std::vector<Polygons> kept_of(parts.size());
    bodies_near.append(layer->polygons);
    // The parts are checked side by side, each only against what of the layer lies within its box: checked against the
    // whole layer, the many parts of a layer of many bodies took almost all of the time of the pass.
    tbb::parallel_for(size_t(0), parts.size(), [&](const size_t k) {
        Polygons          shape  = to_polygons(std::move(parts[k]));
        const BoundingBox extent = get_extents(shape);
        if (! intersection(shape, organic_outlines_into_box(bodies_near.around({ extent }),
                extent.inflated(SCALED_EPSILON))).empty()) {
            kept_of[k] = std::move(shape);
            return;
        }
        // A body ending: its walls go on where an inside is left between them, as the trees inside it see it, but
        // not up to the model of a layer it rises to where it is still left by then, narrowed by the step a layer:
        // there it would touch the model with no interface, under a face that asked for no support or a blocker.
        // Where it has closed before the model comes in, as at fine layers along a slope of the model, it goes on.
        // The model is known on a layer of bodies only, so a dome goes on only under one: over the top of the
        // bodies it would not see the model over it. Within a line of another body of its layer, which would take
        // it in going up, it ends: kept a line off it, its walls would start over its inside. A cut its wall still
        // reaches the wall below over, no deeper than half a line less the step, or a tenth of a line where that is
        // more, as a corner grazed, is lost in the bead.
        const SupportGeneratorLayer *over = i + 1 < bodies.size() ? bodies[i + 1] : nullptr;
        if (over == nullptr || std::abs(over->bottom_z - layer->print_z) > EPSILON)
            return;
        const BoundingBox around = extent.inflated(SCALED_EPSILON + line_width);
        Polygons          clear  = offset(ClipperUtils::clip_clipper_polygons_with_subject_bbox(layer->polygons,
            around), float(line_width));
        const float deep = std::max(0.5f * float(line_width) - float(step), 0.1f * float(line_width));
        if (! intersection(offset(shape, - deep), clear).empty())
            return;
        append(clear, ClipperUtils::clip_clipper_polygons_with_subject_bbox(blocked, around));
        const size_t rise = size_t(std::min(extent.size().x(), extent.size().y()) /
            std::max(coord_t(1), 2 * step)) + 1;
        Polygons outline;
        for (const Polygon &contour : shape)
            if (contour.is_counter_clockwise())
                outline.push_back(contour);
        // The model of a layer stands over the dome of the layer below it, a step a layer narrower from there.
        // A part of it coming in over that keeps the dome off all of it: off only what it covers of it, the dome
        // would ring it with walls over the inside of the body.
        for (size_t j = i + 1; j < std::min(model.size(), i + 1 + rise) && bodies[j] != nullptr; ++ j) {
            // Cut to the box itself: clipped to its edges only, two parts of the model would join along them.
            const Polygons over_model = intersection(ClipperUtils::clip_clipper_polygons_with_subject_bbox(model[j],
                around), Polygons{ around.polygon() });
            if (over_model.empty())
                continue;
            const Polygons left = offset(outline, - float(step) * float(j - i - 1));
            if (left.empty())
                break;
            for (ExPolygon &part_of_model : union_ex(over_model))
                if (! intersection(to_polygons(part_of_model), left).empty())
                    append(clear, to_polygons(std::move(part_of_model)));
        }
        clear = union_(clear);
        // Over its holes clear of all that as well, the dome leaning in over them as over its inside.
        Polygons domed;
        for (const Polygon &contour : shape) {
            Polygon hole = contour;
            hole.reverse();
            if (contour.is_counter_clockwise() || ! intersection(Polygons{ std::move(hole) }, clear).empty())
                domed.push_back(contour);
        }
        Polygons dome = diff(domed, clear);
        // What of it is narrower than half a line prints no bead; opened, a corner keeps clear as well.
        if (! offset(dome, - 0.75f * float(line_width)).empty())
            kept_of[k] = diff(opening(dome, 0.25f * float(line_width)), clear);
    });
    Polygons kept;
    for (Polygons &part : kept_of)
        append(kept, std::move(part));
    if (! kept.empty() && ! (kept = diff(kept, blocked)).empty())
        layer->polygons = union_(layer->polygons, kept);
}

void organic_limit_body_shrink(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, const coord_t step, const coord_t line_width,
    const std::function<void()> &throw_on_cancel)
{
    assert(bodies.size() == roofs.size() && bodies.size() == model.size());
    for (size_t i = 1; i < bodies.size(); ++ i) {
        if (throw_on_cancel)
            throw_on_cancel();
        organic_limit_shrink_of_layer(bodies, roofs, model, step, line_width, i);
    }
}

void organic_limit_hollow_bodies(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, const bool on_model, const coord_t line_width, const coord_t move,
    const coord_t step, const coord_t first_layer_expansion, const std::vector<Polygons> &model_near,
    const std::function<void()> &throw_on_cancel,
    const std::function<Polygons(size_t, const BoundingBox &)> &model_under, OrganicWholeBodies *whole,
    const std::function<coord_t(size_t)> &lean)
{
    const coord_t                     whole_move = organic_whole_move(move, line_width);
    std::optional<OrganicWholeBodies> here;
    if (whole == nullptr)
        whole = &here.emplace(bodies, whole_move, line_width, throw_on_cancel);
    OrganicWholeBodies &kept = *whole;
    kept.finish(model);
    const auto ground = [&](const size_t i) {
        organic_ground_whole_body(kept, bodies, model, whole_move, line_width, first_layer_expansion, i);
    };
    // The next layer to narrow.
    size_t     next   = 1;
    const auto narrow = [&](const size_t i) {
        assert(i == next);
        organic_limit_shrink_of_layer(bodies, roofs, model, step, line_width, i);
        next = i + 1;
    };
    organic_limit_body_growth(bodies, roofs, model, on_model, line_width, move, true, model_near, throw_on_cancel,
        model_under, ground, narrow, lean);
    while (next < bodies.size()) {
        if (throw_on_cancel)
            throw_on_cancel();
        narrow(next);
    }
}

// At fine layers half a line a layer is more than 70 degrees from the vertical, and a wall so stacked curls up: where
// organic_limit_body_growth() lets a body regrow by half a line a layer after a cut and over a strip narrower than a
// line it keeps whole, the walls lean out over nothing, as they do by less on the side of a flare its body leans to. A
// wedge under such a top, a step a layer narrower going down, brings each wall within a step of the wall below. Nothing
// is taken away: no roof loses what holds it, and where a wedge cannot be placed the top stays as it was.
void organic_reach_tops(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, const bool on_model, const coord_t line_width, const coord_t step,
    const std::function<void()> &throw_on_cancel,
    const std::function<Polygons(size_t, const BoundingBox &)> &model_under)
{
    assert(bodies.size() == roofs.size() && bodies.size() == model.size());
    const size_t num_layers = bodies.size();
    if (step >= line_width / 2 || num_layers < 2)
        return;
    const float  half = 0.5f * float(line_width);
    // The tolerance of the round offsets; and what of a top lies beyond them by less than a crumb counts for nothing.
    const float  tolerance = float(scaled<double>(0.002));
    const float  crumb     = float(scaled<double>(0.0025));
    const double arc       = scaled<double>(0.005);
    const auto   adjacent  = [&bodies](const size_t i) {
        return bodies[i] != nullptr && bodies[i - 1] != nullptr &&
            std::abs(bodies[i]->bottom_z - bodies[i - 1]->print_z) <= EPSILON;
    };
    // What holds a layer up besides the bodies below it: the roofs and, where the support may rest on it, the model.
    const auto with_held = [&](Polygons polygons, const size_t below) {
        append(polygons, roofs[below]);
        if (on_model)
            append(polygons, model[below]);
        return polygons;
    };
    // What holds a layer, as far as the step reaches from it, and what the islands of the layer stand on. Found once:
    // the layers below a top stay as they are until all the wedges are found.
    struct Below {
        std::optional<Polygons>     reach;
        std::optional<NearPolygons> under;
    };
    std::vector<Below> lies_below(num_layers);
    const auto split = [](const Polygons &polygons) {
        std::vector<Polygons> islands;
        for (ExPolygon &island : union_ex(polygons))
            islands.emplace_back(to_polygons(std::move(island)));
        return islands;
    };
    // What of top on layer i lies farther than the step from what of the layer below prints a wall, as the limit sees
    // it, in the islands of top standing on that layer: one standing on nothing has nothing to reach down to. A part of
    // a top over a hole of what it stands on is left: a wedge would go down the hole. The islands of top are found
    // where they are needed.
    const auto need_of = [&](const size_t i, const Polygons &top, std::optional<std::vector<Polygons>> &islands) {
        const Polygons &below = bodies[i - 1]->polygons;
        Below          &lies  = lies_below[i];
        if (! lies.reach) {
            Polygons outer;
            for (ExPolygon &part : union_ex(with_held(opening(below, half), i - 1)))
                outer.push_back(std::move(part.contour));
            lies.reach = offset(outer, float(step) + tolerance, jtRound, arc);
        }
        Polygons far = opening(diff(top, *lies.reach), crumb);
        if (far.empty())
            return far;
        const BoundingBox far_box = get_extents(far);
        if (! lies.under) {
            lies.under.emplace();
            lies.under->append(union_(with_held(below, i - 1)));
        }
        if (! islands)
            islands = split(top);
        std::vector<Polygons> parts(islands->size());
        tbb::parallel_for(size_t(0), parts.size(), [&](const size_t k) {
            const Polygons &shape = (*islands)[k];
            if (get_extents(shape).overlap(far_box) && lies.under->touch(shape))
                parts[k] = intersection(ClipperUtils::clip_clipper_polygons_with_subject_bbox(far,
                    get_extents(shape).inflated(SCALED_EPSILON)), shape);
        });
        Polygons need;
        for (Polygons &part : parts)
            append(need, std::move(part));
        return need;
    };
    // Most layers need nothing, which each layer tells alone.
    std::vector<Polygons> needs(num_layers);
    tbb::parallel_for(tbb::blocked_range<size_t>(1, num_layers), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i < range.end(); ++ i) {
            if (throw_on_cancel)
                throw_on_cancel();
            if (adjacent(i)) {
                std::optional<std::vector<Polygons>> islands;
                needs[i] = need_of(i, bodies[i]->polygons, islands);
            }
        }
    });
    if (std::all_of(needs.begin(), needs.end(), [](const Polygons &need) { return need.empty(); }))
        return;
    // Where the support may not rest on the model, the wedges keep out of the model of the layers below as well, the
    // room it leaves going up, as the limit holds the bodies there. The model of the layers below every shadow_every-th
    // layer is kept as one, and that of the layers above it is added layer by layer where it is needed: kept for each
    // layer, it would be held as many times as there are layers. Kept every square root of the number of layers, but
    // no closer than 16 layers apart, it is held about as many times as layers are added to it.
    const size_t          shadow_every = std::max<size_t>(16, size_t(std::ceil(std::sqrt(double(num_layers)))));
    std::vector<Polygons> shadow;
    if (! on_model) {
        // Up to the entry the top layer reads, see below.
        shadow.assign((num_layers - 2) / shadow_every + 1, Polygons());
        for (size_t k = 1; k < shadow.size(); ++ k) {
            if (throw_on_cancel)
                throw_on_cancel();
            Polygons layers = shadow[k - 1];
            for (size_t j = (k - 1) * shadow_every; j < k * shadow_every; ++ j)
                append(layers, model[j]);
            shadow[k] = union_(layers);
        }
    }
    // Going down, a wedge under each top that needs one, which with the body it lies on makes the top of the layer
    // below.
    std::vector<Polygons> wedges(num_layers);
    Polygons              wedge_above;
    for (size_t i = num_layers - 1; i > 0; -- i) {
        if (throw_on_cancel)
            throw_on_cancel();
        if (! adjacent(i)) {
            wedge_above.clear();
            continue;
        }
        std::optional<std::vector<Polygons>> islands;
        const Polygons top  = wedge_above.empty() ? bodies[i]->polygons : union_(bodies[i]->polygons, wedge_above);
        const Polygons need = wedge_above.empty() ? std::move(needs[i]) : need_of(i, top, islands);
        wedge_above.clear();
        lies_below[i] = {};
        if (need.empty())
            continue;
        // Cut farther from the need than the wedge and the bodies it keeps off reach.
        const BoundingBox box   = get_extents(need).inflated(step + 3 * line_width);
        const Polygons   &below = bodies[i - 1]->polygons;
        const auto        room  = [&]() {
            Polygons out = ClipperUtils::clip_clipper_polygons_with_subject_bbox(model[i - 1], box);
            append(out, ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[i - 1], box));
            if (! on_model && i >= 2) {
                // The model of the layers up to two below.
                const size_t k = (i - 1) / shadow_every;
                append(out, ClipperUtils::clip_clipper_polygons_with_subject_bbox(shadow[k], box));
                for (size_t j = k * shadow_every; j + 1 < i; ++ j)
                    append(out, ClipperUtils::clip_clipper_polygons_with_subject_bbox(model[j], box));
            }
            // A line and a half off the bodies of the layer below the body of the top does not stand on, the wedge
            // above reaching over one not counting: a wedge merging with one going down would part from it going up,
            // the walls between them starting over the inside of the body.
            if (! islands)
                islands = split(top);
            std::vector<Polygons> parts(islands->size());
            tbb::parallel_for(size_t(0), parts.size(), [&](const size_t k) {
                const Polygons   &shape  = (*islands)[k];
                const BoundingBox around = get_extents(shape).inflated(SCALED_EPSILON);
                if (get_extents(shape).overlap(box) && ! intersection(shape,
                        ClipperUtils::clip_clipper_polygons_with_subject_bbox(need, around)).empty())
                    parts[k] = intersection(shape,
                        ClipperUtils::clip_clipper_polygons_with_subject_bbox(bodies[i]->polygons, around));
            });
            NearPolygons standing;
            for (Polygons &part : parts)
                standing.append(std::move(part));
            parts = split(below);
            tbb::parallel_for(size_t(0), parts.size(), [&](const size_t k) {
                if (get_extents(parts[k]).overlap(box) && ! standing.touch(parts[k]))
                    parts[k] = offset(parts[k], 1.5f * float(line_width));
                else
                    parts[k].clear();
            });
            for (Polygons &part : parts)
                append(out, std::move(part));
            return out;
        };
        // Shrunk with round joins and closed by a crumb first: a notch or a slit where a wedge meets the body it lies
        // on, mitred or left open, would widen going down into a spike or a hole.
        Polygons     closed, out;
        NearPolygons near;
        tbb::parallel_invoke([&] { out = room(); },
            [&] {
                closed = closing(ClipperUtils::clip_clipper_polygons_with_subject_bbox(top, box), crumb,
                    crumb + float(step), jtRound, arc);
            },
            [&] { near.append(offset(need, float(step) + 2.f * tolerance, jtRound, arc)); });
        const Polygons shrunk = opening(diff(closed, out), crumb);
        // Whole islands of what it adds to the body below near the need: one cut across would leave a notch in the top
        // below, which shrinking going down widens. One in a hole of the body stays off the need, as the need does. A
        // wedge keeps a crumb of the body under it, so that it merges with the body rather than touching it; and it is
        // cut to the box, outside which the cut outlines are no longer those of the bodies, the model or the roofs.
        std::vector<Polygons> pieces =
            split(diff(shrunk, ClipperUtils::clip_clipper_polygons_with_subject_bbox(below, box)));
        std::vector<char>     by_need(pieces.size());
        tbb::parallel_for(size_t(0), pieces.size(), [&](const size_t k) { by_need[k] = near.touch(pieces[k]); });
        Polygons              kept;
        for (size_t k = 0; k < pieces.size(); ++ k)
            if (by_need[k])
                append(kept, std::move(pieces[k]));
        Polygons wedge = kept.empty() ? Polygons() :
            intersection(intersection(shrunk, offset(kept, crumb)), Polygons{ box.polygon() });
        wedges[i - 1] = wedge;
        wedge_above   = std::move(wedge);
    }
    // Going up, a wedge is kept where it stands within the step of what lies below it, a diagonal of the step at a
    // corner, and of the wedges kept there: one whose foot the model, a body apart, a hole of what it stands on or a
    // gap between layers cut off would stand in the air, and kept as far out as the limit keeps a body would climb by
    // half a line a layer over the cut, as the top did, only lower down. So over the cut it grows back by the step a
    // layer, and what it does not reach of a top stays as the limit left it. On the first layer it stands on the bed or
    // the raft; on the lowest layer of bodies standing on the model it is dropped, as over a gap between layers. The
    // model it stands on is the model under it, see organic_model_under(), where model_under gives it: the model of
    // the collision holds the gaps around the model and the support blockers, which hold nothing up.
    for (size_t i = 0; i < num_layers; ++ i) {
        if (wedges[i].empty())
            continue;
        if (throw_on_cancel)
            throw_on_cancel();
        Polygons added;
        if (i == 0)
            added = std::move(wedges[i]);
        else if (adjacent(i)) {
            // Cut farther from the wedge than what reaches it.
            const BoundingBox box  = get_extents(wedges[i]).inflated(2 * line_width);
            Polygons          from = ClipperUtils::clip_clipper_polygons_with_subject_bbox(bodies[i - 1]->polygons,
                box);
            append(from, ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[i - 1], box));
            if (on_model)
                append(from, model_under ? model_under(i - 1, box) :
                                           ClipperUtils::clip_clipper_polygons_with_subject_bbox(model[i - 1], box));
            NearPolygons body;
            body.grow = float(SCALED_EPSILON);
            body.append(ClipperUtils::clip_clipper_polygons_with_subject_bbox(bodies[i]->polygons, box));
            // Mitred, a corner of it reaches the corner of the wedge, a diagonal of the step out.
            for (ExPolygon &part : union_ex(intersection(wedges[i],
                     offset(union_(from), float(step) + 2.f * tolerance, jtMiter, DefaultMiterLimit))))
                if (Polygons shape = to_polygons(std::move(part)); body.touch(shape))
                    append(added, std::move(shape));
        }
        if (! added.empty())
            bodies[i]->polygons = union_(bodies[i]->polygons, added);
    }
}

// A stretch of a line or a loop of a roof that hangs, with the point a tip holding it stands on.
struct RoofStretch
{
    Vec2d    at;
    Polyline along;
};

// The point distance along a polyline from its start, or its end.
static Vec2d point_along(const Polyline &polyline, double distance)
{
    for (size_t i = 0; i + 1 < polyline.size(); ++ i) {
        const Vec2d  a      = polyline.points[i].cast<double>();
        const Vec2d  b      = polyline.points[i + 1].cast<double>();
        const double length = (b - a).norm();
        if (distance <= length)
            return length > 0. ? Vec2d(a + (b - a) * (distance / length)) : a;
        distance -= length;
    }
    return polyline.last_point().cast<double>();
}

// The distance of a point from a polyline.
static double distance_to(const Polyline &polyline, const Point &point)
{
    double distance = std::numeric_limits<double>::max();
    for (size_t i = 0; i + 1 < polyline.size(); ++ i)
        distance = std::min(distance, Line(polyline.points[i], polyline.points[i + 1]).distance_to(point));
    return distance;
}

// Polygons that tell whether a point lies in them as contains() of all of them does, looking only at those whose boxes
// hold it: a point lies in none of the others, nor on one of them. The boxes are kept in a grid of cells about as large
// as a polygon on average, so that a roof split into many stretches by many tips does not test each end against all.
class PointInPolygons
{
public:
    explicit PointInPolygons(Polygons polygons) : m_polygons(std::move(polygons))
    {
        m_boxes.reserve(m_polygons.size());
        for (const Polygon &polygon : m_polygons) {
            m_boxes.emplace_back(get_extents(polygon));
            m_box.merge(m_boxes.back());
        }
        if (m_polygons.empty())
            return;
        const Vec2d  size = m_box.size().cast<double>();
        const double cell = std::max(std::sqrt(std::max(size.x() * size.y(), 1.) / double(m_polygons.size())), 1.);
        m_cell    = coord_t(std::max(cell, std::max(size.x(), size.y()) / 1024.));
        m_columns = size_t(size.x() / double(m_cell)) + 1;
        m_rows    = size_t(size.y() / double(m_cell)) + 1;
        m_cells.assign(m_columns * m_rows, {});
        for (size_t i = 0; i < m_boxes.size(); ++ i)
            for (size_t row = this->row(m_boxes[i].min.y()); row <= this->row(m_boxes[i].max.y()); ++ row)
                for (size_t column = this->column(m_boxes[i].min.x()); column <= this->column(m_boxes[i].max.x());
                     ++ column)
                    m_cells[row * m_columns + column].push_back(i);
    }

    bool contains(const Point &point) const
    {
        if (m_polygons.empty() || ! m_box.contains(point))
            return false;
        bool inside = false;
        for (const size_t i : m_cells[this->row(point.y()) * m_columns + this->column(point.x())])
            if (m_boxes[i].contains(point)) {
                const bool in = Slic3r::contains(m_polygons[i], point, false);
                // On the border of one of them, which contains() takes as inside them all.
                if (! in && Slic3r::contains(m_polygons[i], point, true))
                    return true;
                inside = inside != in;
            }
        return inside;
    }

private:
    size_t column(const coord_t x) const { return size_t((x - m_box.min.x()) / m_cell); }
    size_t row(const coord_t y) const { return size_t((y - m_box.min.y()) / m_cell); }

    Polygons                         m_polygons;
    std::vector<BoundingBox>         m_boxes;
    BoundingBox                      m_box;
    coord_t                          m_cell    = 1;
    size_t                           m_columns = 0;
    size_t                           m_rows    = 0;
    std::vector<std::vector<size_t>> m_cells;
};

// The edges of an outline whose boxes overlap box.
static void append_edges_near(Lines &edges, const Polygon &outline, const BoundingBox &box)
{
    for (const Line &edge : to_lines(outline)) {
        BoundingBox span;
        span.merge(edge.a);
        span.merge(edge.b);
        if (span.overlap(box))
            edges.push_back(edge);
    }
}

// Whether an end of what diff_pl() leaves of a line outside polygons lies on them: whether they hold it grown by
// SCALED_EPSILON. It lies in none of them, so its distance from their outlines tells, but where it is about that far,
// and near a sliver, which may be gone or turned once rounded: there they are grown. Growing all of them for every
// test, to look at the ends of a few lines, took most of the time of a wide roof.
class EndsOnPolygons
{
public:
    // The polygons have to outlive it.
    explicit EndsOnPolygons(const Polygons &polygons) : m_polygons(polygons), m_shapes(polygons.size())
    {
        tbb::parallel_for(size_t(0), polygons.size(), [&](const size_t i) {
            m_shapes[i] = { get_extents(polygons[i]),
                std::abs(polygons[i].area()) <= sliver_width * polygons[i].length() };
        });
    }

    // For the ends within a box, by the edges near it only. Those of several boxes may be asked side by side.
    class Within
    {
    public:
        Within(EndsOnPolygons &all, const BoundingBox &box) : m_all(all), m_box(box.inflated(coord_t(beyond()) + 1)) {}

        bool holds(const Point &end)
        {
            if (! m_outlines) {
                Lines outlines, slivers;
                for (size_t i = 0; i < m_all.m_polygons.size(); ++ i)
                    if (m_all.m_shapes[i].box.overlap(m_box))
                        append_edges_near(m_all.m_shapes[i].sliver ? slivers : outlines, m_all.m_polygons[i], m_box);
                m_outlines.emplace(std::move(outlines));
                m_slivers.emplace(std::move(slivers));
            }
            const double apart = m_outlines->distance_from_lines<false>(end);
            if (m_slivers->distance_from_lines<false>(end) > beyond()) {
                if (apart < SCALED_EPSILON - rounding)
                    return true;
                if (apart > beyond())
                    return false;
            }
            std::call_once(m_all.m_grow, [this]() {
                m_all.m_grown.emplace(offset(m_all.m_polygons, float(SCALED_EPSILON))); });
            return m_all.m_grown->contains(end);
        }

    private:
        using Outlines = AABBTreeLines::LinesDistancer<Line>;

        EndsOnPolygons         &m_all;
        const BoundingBox       m_box;
        std::optional<Outlines> m_outlines;
        std::optional<Outlines> m_slivers;
    };

private:
    static constexpr double rounding     = 10.;
    static constexpr double sliver_width = 10.;
    // A mitered corner reaches up to DefaultMiterLimit times the offset from the outline.
    static double beyond() { return DefaultMiterLimit * SCALED_EPSILON + rounding; }

    struct Shape {
        BoundingBox box;
        bool        sliver = false;
    };
    const Polygons                &m_polygons;
    std::vector<Shape>             m_shapes;
    std::once_flag                 m_grow;
    std::optional<PointInPolygons> m_grown;
};

// What of loops lies outside clip, as diff_pl() of them, closed, gives it: a loop split where it starts joined again
// there, and one wholly outside clip a path closed on itself. diff_pl() rejoins the pieces by comparing every two of
// them, which on a wide roof split by many tips takes long; here the two pieces of a loop that meet where it starts are
// found by that point and joined across it, in the place diff_pl() leaves the first of them. Such a stretch may run the
// other way than diff_pl() leaves it, which tells the stretches apart only by their order and their ends.
static Polylines diff_loops_pl(const Polygons &loops, const Polygons &clip)
{
    Polylines paths;
    paths.reserve(loops.size());
    std::unordered_map<Point, std::vector<size_t>, PointHash> starts;
    for (const Polygon &loop : loops)
        if (! loop.empty()) {
            paths.emplace_back(loop.split_at_first_point());
            starts.emplace(loop.points.front(), std::vector<size_t>());
        }
    Polylines pieces = diff_pl(paths, clip);
    for (size_t i = 0; i < pieces.size(); ++ i)
        for (const Point &end : { pieces[i].first_point(), pieces[i].last_point() })
            if (auto it = starts.find(end); it != starts.end() && (it->second.empty() || it->second.back() != i))
                it->second.push_back(i);
    std::vector<bool> joined(pieces.size(), false);
    for (auto &[start, ends] : starts) {
        if (ends.size() != 2)
            continue;
        // The piece ending where the loop starts goes on with the one starting there, in the place of the first.
        Polyline &ending   = pieces[ends.front()];
        Polyline &starting = pieces[ends.back()];
        if (ending.last_point() != start)
            ending.reverse();
        if (starting.first_point() != start)
            starting.reverse();
        ending.points.insert(ending.points.end(), starting.points.begin() + 1, starting.points.end());
        joined[ends.back()] = true;
    }
    Polylines result;
    result.reserve(pieces.size());
    for (size_t i = 0; i < pieces.size(); ++ i)
        if (! joined[i])
            result.push_back(std::move(pieces[i]));
    return result;
}

// A roof line bridges between what it passes over, not between what lies within reach of it: a line between two bodies
// running along the gap between them passes over neither. The stretches of the lines of a roof in the directions angles,
// sampled pitch apart, outside touched, that are longer than bridge between two points of touched, or than end where they
// end in the air, with the point a tip holding each stands on: its middle, or tip_radius in from its end in the air.
static std::vector<RoofStretch> organic_hanging_roof_stretches(const Polygons &roof, const Polygons &touched,
    const std::vector<double> &angles, const double pitch, const double bridge, const double end, const double tip_radius)
{
    std::vector<std::vector<RoofStretch>> found(angles.size());
    tbb::parallel_for(size_t(0), angles.size(), [&](const size_t direction) {
        const double angle = angles[direction];
        const auto   turn  = [angle](Polygons polygons) {
            tbb::parallel_for(size_t(0), polygons.size(), [&](const size_t i) { polygons[i].rotate(- angle); });
            return polygons;
        };
        NearPolygons part, beside;
        part.append(turn(roof));
        beside.append(turn(touched));
        EndsOnPolygons    bearing(beside.polygons);
        const BoundingBox box = get_extents(part.polygons);
        Polylines         lines;
        for (auto k = std::ceil(double(box.min.y()) / pitch); k * pitch <= double(box.max.y()); ++ k)
            lines.emplace_back(Point(box.min.x() - 1, coord_t(k * pitch)), Point(box.max.x() + 1, coord_t(k * pitch)));
        const Eigen::Rotation2Dd back(angle);
        // Clipped in bands of lines side by side, each by the outlines near it: a wide roof has many lines, and lies
        // over many bodies. The bands are joined from the last to the first, as Clipper2 gives lines clipped at once.
        constexpr size_t                      band_size = 32;
        std::vector<std::vector<RoofStretch>> bands((lines.size() + band_size - 1) / band_size);
        tbb::parallel_for(size_t(0), bands.size(), [&](const size_t band) {
            const auto first_line = lines.begin() + band * band_size;
            const auto last_line  = lines.begin() + std::min(lines.size(), (band + 1) * band_size);
            const Polylines   here(first_line, last_line);
            // Not get_extents(), which takes level lines for no box.
            const BoundingBox around = BoundingBox(here.front().first_point(),
                here.back().last_point()).inflated(SCALED_EPSILON);
            const auto        near   = [&around](const NearPolygons &polygons) {
                return organic_outlines_into_box(polygons.around({ around }), around);
            };
            EndsOnPolygons::Within bearing_here(bearing, around);
            for (const Polyline &stretch : diff_pl(intersection_pl(here, near(part)), near(beside))) {
                const double length = stretch.length();
                // Held whatever its ends lie on.
                if (length <= std::min(bridge, end))
                    continue;
                const bool first = bearing_here.holds(stretch.first_point());
                const bool last  = bearing_here.holds(stretch.last_point());
                if (length <= (first && last ? bridge : end))
                    continue;
                const Vec2d  a = stretch.first_point().cast<double>(), b = stretch.last_point().cast<double>();
                const Vec2d  along = (b - a) / length;
                const double in    = std::min(tip_radius, 0.5 * length);
                const Vec2d  at    = first == last ? Vec2d(0.5 * (a + b)) :
                    first ? Vec2d(b - along * in) : Vec2d(a + along * in);
                bands[bands.size() - 1 - band].push_back({ back * at,
                    Polyline(Point((back * a).cast<coord_t>()), Point((back * b).cast<coord_t>())) });
            }
        });
        for (std::vector<RoofStretch> &stretches : bands)
            append(found[direction], std::move(stretches));
    });
    std::vector<RoofStretch> result;
    for (std::vector<RoofStretch> &stretches : found)
        append(result, std::move(stretches));
    return result;
}

// How the fill prints the loops of a roof, see organic_roof_loop_fill().
struct RoofLoopFill
{
    // The spacing of its lines, see organic_roof_spacing(), the distance between its loops in a dense roof: it takes a
    // roof in by half of it.
    double spacing;
    // What it clips off the end of the last loop of a spiral, see organic_roof_loop_clip().
    double clip;
    // The shortest path the paths keep: a quarter of the narrower of a support line and a roof line, see
    // organic_remove_dots().
    double dot;
    // The shortest loop a sparse roof prints as an outline where its spiral prints nothing: a roof line once its seam
    // is clipped by 0.15 of the spacing, see organic_missed_outlines().
    double outline;
    // Whether the fill prints any of a loop length long: a spiral leaves a dot of it at least, or clips all of it off
    // and a sparse roof prints its outline. A dense roof prints none, but a loop a spiral clips off whole is shorter
    // than outline there.
    bool prints(const double length) const { return length >= clip + dot || (length <= clip && length >= outline); }
};

// The islands of a roof printed in loops: those the fill prints something of, and those it prints nothing of, dead. It
// takes an island in by half its spacing and prints a loop along what is left: of a dead island none of those loops
// prints, see RoofLoopFill::prints(), or nothing is left.
struct RoofIslands
{
    Polygons printed;
    Polygons dead;
};

static RoofIslands organic_roof_islands(const Polygons &roof, const RoofLoopFill &fill)
{
    ExPolygons               islands = union_ex(roof);
    std::vector<BoundingBox> boxes;
    boxes.reserve(islands.size());
    for (const ExPolygon &island : islands)
        boxes.push_back(get_extents(island.contour));
    std::vector<char> printed(islands.size(), false);
    for (const Polygon &loop : offset(islands, - float(.5 * fill.spacing)))
        if (! loop.empty() && fill.prints(loop.length())) {
            // A loop lies inside the island it was taken in from.
            const Point &point = loop.points.front();
            for (size_t i = 0; i < islands.size(); ++ i)
                if (boxes[i].contains(point) && islands[i].contains(point)) {
                    printed[i] = true;
                    break;
                }
        }
    RoofIslands out;
    for (size_t i = 0; i < islands.size(); ++ i)
        append(printed[i] ? out.printed : out.dead, to_polygons(std::move(islands[i])));
    return out;
}

// A roof printed in loops, concentric or as a spiral, lays them along its outline, the outermost about half a line in,
// as a wall. The positions of the others are not known before the paths, as those of lines are not, so they are taken
// a quarter of a line apart as well: the outline of the roof taken in by half a line, two pitches, and then by a pitch
// at a time. A part of a roof narrower than a line gets no loop. The fill takes its outermost loop in by half its
// spacing, a little less than half a line, so a part a little narrower than a line may print one. The islands the fill
// prints nothing of, see organic_roof_islands(), are to be left out of roof: they get no loop either. The outline of a
// roof over tips is a union of their discs, of thousands of points: simplified to a quarter of that pitch, which the
// loops do not tell apart.
static Polygons organic_roof_loops(const Polygons &roof, const double pitch)
{
    const Polygons outline = polygons_simplify(union_(roof), 0.25 * pitch);
    Polygons       loops;
    for (int k = 0;; ++ k) {
        Polygons ring = offset(outline, - float((double(k) + 2.) * pitch));
        if (ring.empty())
            break;
        append(loops, std::move(ring));
    }
    return loops;
}

// The parts of a roof printed in loops narrower than a line, which get no loop, see organic_roof_loops(): what an
// opening by half a line takes away, but the slivers it leaves along a curved outline, a few microns wide.
static Polygons organic_roof_narrow(const Polygons &roof, const coord_t line_width)
{
    return opening(diff(roof, opening(roof, .5f * float(line_width))), scaled<float>(.005));
}

// The spacing of the beads of a roof printed with lines line_width wide at layers layer_height thick, a little less
// than a line: the fill takes a roof in by half of it, see Fill::fill_surface(), and lays its lines and loops in what
// is left.
static double organic_roof_spacing(const coord_t line_width, const double layer_height)
{
    return std::max(double(line_width) - (1. - 0.25 * PI) * layer_height, .5 * double(line_width));
}

// How the fill prints the loops of a roof printed with lines roof_width wide, or line_width if that is 0, at layers
// layer_height thick, under support lines line_width wide, clipping clip off the end of a loop, see
// organic_roof_loop_clip().
static RoofLoopFill organic_roof_loop_fill(const coord_t line_width, const coord_t roof_width,
    const double layer_height, const coord_t clip)
{
    const coord_t width   = roof_width > 0 ? roof_width : line_width;
    const double  spacing = organic_roof_spacing(width, layer_height);
    return { spacing, double(clip), .25 * double(std::min(line_width, width)), double(width) + .15 * spacing };
}

// The loops the fill prints through narrow, the parts of roof narrower than a line, see organic_roof_narrow(): it
// takes the roof in by half its spacing, see RoofLoopFill, and prints a loop along what is left, so a part at least
// that spacing wide holds one along its middle, and a narrower one nothing. A loop running on from such a part into the
// rest of the roof, across a neck between two wider parts, say, is taken whole: over the neck it runs from one of them
// to the other. A loop the fill prints nothing of, see RoofLoopFill::prints(), is left out.
static Polygons organic_roof_narrow_loops(const Polygons &roof, const Polygons &narrow, const RoofLoopFill &fill)
{
    if (narrow.empty())
        return {};
    std::vector<BoundingBox> boxes;
    boxes.reserve(narrow.size());
    for (const Polygon &part : narrow)
        boxes.push_back(get_extents(part));
    Polygons loops;
    for (Polygon &loop : offset(union_(roof), - float(.5 * fill.spacing))) {
        if (! fill.prints(loop.length()))
            continue;
        // The parts near the loop, a hole with its outline, whose box holds its own.
        const BoundingBox box = get_extents(loop);
        Polygons          near;
        for (size_t i = 0; i < narrow.size(); ++ i)
            if (boxes[i].overlap(box))
                near.push_back(narrow[i]);
        if (! near.empty() && ! intersection_pl(Polygons{ loop }, near).empty())
            loops.push_back(std::move(loop));
    }
    return loops;
}

// The parts of narrow, those of a roof printed in loops narrower than a line, see organic_roof_narrow(), that one of
// loops, those the fill prints through them, see organic_roof_narrow_loops(), passes over: a loop lies half the
// spacing in from the outline of the roof, and its bead reaches out to it.
static Polygons organic_roof_narrow_printed(const Polygons &narrow, const Polygons &loops, const RoofLoopFill &fill)
{
    if (narrow.empty() || loops.empty())
        return {};
    return intersection(narrow, contour_to_polygons(loops, float(fill.spacing)));
}

// What the fill prints nothing of in roof, printed in loops: its islands none of whose loops it prints, see
// organic_roof_islands(), and of the others the parts narrower than a line that no loop it prints passes over, see
// organic_roof_narrow_printed(), but the slivers they leave along a curved outline, a few microns wide.
static Polygons organic_roof_silent(const Polygons &roof, const coord_t line_width, const RoofLoopFill &fill)
{
    RoofIslands    islands = organic_roof_islands(roof, fill);
    const Polygons narrow  = organic_roof_narrow(islands.printed, line_width);
    if (! narrow.empty())
        append(islands.dead, opening(diff(narrow, organic_roof_narrow_printed(narrow,
            organic_roof_narrow_loops(islands.printed, narrow, fill), fill)), scaled<float>(.005)));
    return islands.dead;
}

static Polygons organic_roof_silent(const Polygons &roof, const coord_t line_width, const coord_t roof_line_width,
    const coord_t layer_height, const coord_t roof_loop_clip, const bool roof_lines)
{
    RoofLoopFill fill = organic_roof_loop_fill(line_width, roof_line_width, double(layer_height), roof_loop_clip);
    // Of an island its lines miss the fill prints the outline, as of one whose loops a spiral clips off whole, see
    // organic_missed_outlines().
    if (roof_lines)
        fill.clip = std::numeric_limits<double>::max();
    return organic_roof_silent(roof, line_width, fill);
}

std::vector<Polygons> organic_leave_out_silent_roofs(const SupportGeneratorLayersPtr &bodies,
    const std::vector<SupportGeneratorLayersPtr> &roof_layers, std::vector<Polygons> &roofs, const coord_t line_width,
    const coord_t roof_line_width, const coord_t layer_height, const coord_t roof_loop_clip, const bool roof_lines,
    const bool own_filament)
{
    std::vector<Polygons> in_contacts(roofs.size());
    tbb::parallel_for(size_t(0), roofs.size(), [&](const size_t l) {
        const SupportGeneratorLayer *body = bodies[l];
        if (roofs[l].empty() || body == nullptr || body->bottom_z < EPSILON)
            return;
        Polygons silent = intersection(organic_roof_silent(roofs[l], line_width, roof_line_width, layer_height,
            roof_loop_clip, roof_lines), body->polygons);
        // A base interface prints as the body does, over a bottom interface too.
        for (const SupportGeneratorLayer *roof : roof_layers[l])
            if (! silent.empty() && roof->layer_type != SupporLayerType::Base)
                silent = diff(silent, roof->layer_type == SupporLayerType::BottomInterface ||
                    (own_filament && roof->layer_type == SupporLayerType::TopContact) ?
                        roof->polygons : roof->bottom_interface_polygons);
        if (silent.empty())
            return;
        silent = offset(silent, float(SCALED_EPSILON));
        roofs[l].clear();
        for (SupportGeneratorLayer *roof : roof_layers[l]) {
            if (roof->layer_type == SupporLayerType::TopContact)
                append(in_contacts[l], intersection(roof->polygons, silent));
            roof->polygons = diff(roof->polygons, silent);
            append(roofs[l], roof->polygons);
        }
    });
    return in_contacts;
}

void organic_take_narrow_base_interfaces(const SupportGeneratorLayersPtr &bodies,
    const SupportGeneratorLayersPtr &base_interfaces, std::vector<Polygons> &roofs, std::vector<Polygons> &base_roofs,
    const coord_t line_width, const coordf_t raft_top)
{
    assert(bodies.size() == base_interfaces.size() && bodies.size() == roofs.size());
    assert(base_roofs.empty() || base_roofs.size() == bodies.size());
    // The parts are found on all the layers first, as each layer looks at the one below.
    std::vector<Polygons> taken(bodies.size());
    std::vector<char>     whole_roof(bodies.size(), 0);
    tbb::parallel_for(size_t(0), bodies.size(), [&](const size_t l) {
        const SupportGeneratorLayer *body = bodies[l];
        const SupportGeneratorLayer *roof = base_interfaces[l];
        if (body == nullptr || roof == nullptr || body->bottom_z < EPSILON || body->print_z < raft_top + EPSILON ||
            std::abs(body->bottom_z - roof->bottom_z) > EPSILON || roof->polygons.empty())
            return;
        // With the gaps of the body narrower than a line between the parts of the interface, as between the discs of
        // tips side by side, which a wall would run round.
        const Polygons others = diff(roofs[l], roof->polygons);
        const Polygons whole  = union_(body->polygons, roof->polygons);
        const Polygons region = diff(intersection(closing(roof->polygons, 0.5f * float(line_width)), whole), others);
        const Polygons wide   = opening(region, 3.f * float(line_width));
        // Not the slivers along the wide parts, as at their corners.
        const Polygons narrow = wide.empty() ? region : opening(diff(region, wide), 0.25f * float(line_width));
        if (narrow.empty())
            return;
        Polygons below;
        if (l > 0) {
            below = roofs[l - 1];
            if (bodies[l - 1] != nullptr)
                append(below, bodies[l - 1]->polygons);
        }
        // Not where it reaches a line or more past them, as from body to body, and three lines round that place: the
        // lines of the interface run on over the gap, while the walls of the bodies would turn back at it.
        const Polygons bridged = opening(diff(narrow, below), 0.5f * float(line_width) - float(SCALED_EPSILON));
        whole_roof[l] = bridged.empty() && wide.empty();
        if (bridged.empty()) {
            taken[l] = narrow;
            return;
        }
        const Polygons stays = offset(bridged, 3.f * float(line_width));
        for (ExPolygon &part : union_ex(narrow)) {
            Polygons polygons = to_polygons(std::move(part));
            if (intersection(polygons, bridged).empty())
                append(taken[l], std::move(polygons));
            else
                append(taken[l], opening(diff(polygons, stays), 0.25f * float(line_width)));
        }
    });
    tbb::parallel_for(size_t(0), bodies.size(), [&](const size_t l) {
        if (taken[l].empty())
            return;
        SupportGeneratorLayer *body   = bodies[l];
        SupportGeneratorLayer *roof   = base_interfaces[l];
        const Polygons         others = diff(roofs[l], roof->polygons);
        body->polygons = union_(body->polygons, taken[l]);
        roof->polygons = whole_roof[l] ? Polygons() : diff(roof->polygons, taken[l]);
        roofs[l]       = union_(others, roof->polygons);
        if (! base_roofs.empty())
            base_roofs[l] = roof->polygons;
        body->narrow_interface = std::move(taken[l]);
    });
}

coord_t organic_roof_loop_clip(const SupportParameters &params)
{
    return params.contact_fill_pattern == ipSpiralInset ? scaled<coord_t>(.5 * params.top_interface_spacing) : 0;
}

// A loop of a roof hangs as a line does, see organic_hanging_roof_stretches(), and it bends: the bend of a bead over
// nothing hangs too, see run_hangs() in OrganicToolpaths.cpp. Of stretches, what of the loops lies outside touched,
// see diff_loops_pl(), and then perhaps within a load, those longer than bridge between two points of touched, or than
// end where they end in the air or bend away from the line between their ends by more than a line, with the point a
// tip holding each stands on: its middle along it, or tip_radius in from its end in the air.
static std::vector<RoofStretch> organic_hanging_roof_loop_stretches(Polylines stretches, const Polygons &touched,
    const double bridge, const double end, const double tip_radius, const double line_width)
{
    std::vector<RoofStretch> result;
    EndsOnPolygons           bearing_all(touched);
    EndsOnPolygons::Within   bearing(bearing_all, get_extents(touched).inflated(1));
    for (Polyline &stretch : stretches) {
        const double length = stretch.length();
        // Held whatever its ends lie on and however it bends.
        if (length <= std::min(bridge, end))
            continue;
        const bool   first  = bearing.holds(stretch.first_point());
        const bool   last   = bearing.holds(stretch.last_point());
        const Line   chord(stretch.first_point(), stretch.last_point());
        const bool   bent   = std::any_of(stretch.points.begin(), stretch.points.end(),
            [&chord, line_width](const Point &point) { return chord.distance_to(point) > line_width; });
        if (length <= (first && last && ! bent ? bridge : end))
            continue;
        const double in = std::min(tip_radius, 0.5 * length);
        const Vec2d  at = point_along(stretch, first == last ? 0.5 * length : first ? length - in : in);
        result.push_back({ at, std::move(stretch) });
    }
    return result;
}

bool organic_widens_cut_as_it_is(const Polygons &cut, const float delta)
{
    const double shortest = std::abs(double(delta)) * ClipperOffsetShortestEdgeFactor;
    for (const Polygon &polygon : cut) {
        // It drops a point only next to one closer than that: the first it drops is closer to a point next to it.
        bool drops = false;
        for (size_t j = 0, k = polygon.size() - 1; j < polygon.size() && ! drops; k = j ++)
            drops = (polygon[j] - polygon[k]).cast<double>().squaredNorm() < shortest * shortest;
        if (! drops || polygon.area() <= 0.)
            continue;
        const Polygons kept = offset_input(Polygons{ polygon }, delta);
        if (kept.empty() || kept.front().area() <= 0.)
            return false;
        // The edges it joins past the points it drops, each from the point it keeps before them, as it keeps the first,
        // with the box around them and the points it joins past.
        const Points                               &left = kept.front().points;
        const size_t                                n    = left.size();
        std::vector<std::pair<size_t, BoundingBox>> joined;
        for (size_t i = 0, j = 0; i < polygon.size(); ++ i)
            if (j < n && polygon[i] == left[j])
                ++ j;
            else {
                if (joined.empty() || joined.back().first != j - 1) {
                    joined.emplace_back(j - 1, BoundingBox());
                    joined.back().second.merge(left[j - 1]);
                    joined.back().second.merge(left[j % n]);
                }
                joined.back().second.merge(polygon[i]);
            }
        const auto crosses = [&left, n](const size_t a, const size_t c) {
            const size_t b = (a + 1) % n;
            const size_t d = (c + 1) % n;
            return c != a && c != b && d != a &&
                (left[c] == left[a] || left[c] == left[b] || left[d] == left[a] || left[d] == left[b] ||
                    Geometry::segments_intersect(left[a], left[b], left[c], left[d]));
        };
        // An edge it keeps of the polygon, which does not cross itself, crosses or touches one it joins only with an
        // end between that one and the points it joins past, or on their border, within their box, but where it passes
        // through an end of that one, as the polygon did; of two edges it joins that cross or touch, one has an end in
        // the box of the other. The points within a box are found among those as far along x; where more than 32 of
        // them are, as along a straight side of the polygon with many small teeth, among those as far along y where
        // those are fewer, the points sorted along y the first time.
        std::array<std::vector<size_t>, 2> sorted;
        const auto sort_along = [&left, &sorted, n](const int axis) {
            sorted[axis].resize(n);
            std::iota(sorted[axis].begin(), sorted[axis].end(), 0);
            std::sort(sorted[axis].begin(), sorted[axis].end(),
                [&left, axis](const size_t l, const size_t r) { return left[l](axis) < left[r](axis); });
        };
        sort_along(0);
        const auto within = [&left, &sorted](const int axis, const BoundingBox &box) {
            const std::vector<size_t> &by = sorted[axis];
            const auto first = std::lower_bound(by.begin(), by.end(), box.min(axis),
                [&left, axis](const size_t l, const coord_t v) { return left[l](axis) < v; });
            const auto last  = std::upper_bound(first, by.end(), box.max(axis),
                [&left, axis](const coord_t v, const size_t r) { return v < left[r](axis); });
            return std::make_pair(first, last);
        };
        for (const auto &[a, box] : joined) {
            auto run = within(0, box);
            if (run.second - run.first > 32) {
                if (sorted[1].empty())
                    sort_along(1);
                if (const auto along_y = within(1, box); along_y.second - along_y.first < run.second - run.first)
                    run = along_y;
            }
            for (auto it = run.first; it != run.second; ++ it)
                if (box.contains(left[*it]) && (crosses(a, *it) || crosses(a, (*it + n - 1) % n)))
                    return false;
        }
    }
    return true;
}

std::optional<Polygons> organic_widen_part(const ExPolygon &island, const BoundingBox &extents, const Polygons &part,
    const BoundingBox &box, const float delta, size_t *points)
{
    if (points != nullptr)
        *points = 0;
    if (part.empty())
        return Polygons();
    // A part within the box is all of the island.
    if (box.contains(get_extents(part)))
        return std::nullopt;
    // Within the box exactly: the clip keeps the far corners of the island and joins them outside the box, where the
    // contour may wind the other way and, widened, cover nothing. Where the widening would not keep the cut as it is,
    // see organic_widens_cut_as_it_is(), the island is cut by a box a little larger instead, a few times, its corners
    // moved aslant differently each time, and last by a box as much larger as delta, where a gentle tip of the island
    // is wider: widened, the cut is the island widened within the box all the same. A box that takes in all of the
    // island takes it whole.
    if (const Polygons cut = intersection(part, Polygons{box.polygon()}); organic_widens_cut_as_it_is(cut, delta))
        return offset(cut, delta, jtRound, scaled<double>(0.005));
    const auto step = coord_t(std::ceil(4. * std::abs(double(delta)) * ClipperOffsetShortestEdgeFactor));
    const auto far  = coord_t(std::ceil(std::abs(double(delta))));
    const std::array<Point, 4> margins = { Point(step, 2 * step), Point(2 * step, step), Point(3 * step, 3 * step),
        Point(far, far) };
    if (step > 0)
        for (size_t k = 0; k < margins.size(); ++ k) {
            const BoundingBox around(box.min - margins[k], box.max + margins[k]);
            if (around.contains(extents))
                break;
            if (const Polygons cut = intersection(ClipperUtils::clip_clipper_polygons_with_subject_bbox(island, around),
                    Polygons{around.polygon()});
                organic_widens_cut_as_it_is(cut, delta)) {
                if (points != nullptr && k + 1 == margins.size())
                    *points = count_points(cut);
                return offset(cut, delta, jtRound, scaled<double>(0.005));
            }
        }
    return std::nullopt;
}

Polygons organic_model_under(const PrintObject &object, const TreeModelVolumes &volumes,
    const TreeSupportSettings &config, const size_t layer_idx, const BoundingBox &box, OrganicModelUnderCache *cache)
{
    // A tree rests on the model from a bottom Z distance over the bed, and over the raft, up. The areas are calculated
    // with the collision of radius 0 where the support may rest on the model; else
    // TreeModelVolumes::getPlaceableAreas() returns the collision.
    const size_t num_raft_layers = config.raft_layers.size();
    if (! config.support_rests_on_model || layer_idx < config.z_distance_bottom_layers + num_raft_layers)
        return {};
    const size_t top = layer_idx - config.z_distance_bottom_layers - num_raft_layers;
    if (top >= object.layer_count())
        return {};
    // A branch placed on the model keeps the least XY distance from it, a foot dropped beside a slope the XY distance.
    const coord_t   wider     = std::max<coord_t>(0, config.xy_distance - config.xy_min_distance);
    const Polygons &placeable = volumes.getPlaceableAreas(0, LayerIndex(layer_idx + 1), [] {});
    OrganicModelUnderCache::Whole *kept = nullptr;
    if (cache != nullptr) {
        if (cache->layers.size() <= layer_idx)
            cache->layers.resize(layer_idx + 1);
        kept = &cache->layers[layer_idx];
        // The model under all the areas, once found, answers every box after.
        if (kept->found)
            return ClipperUtils::clip_clipper_polygons_with_subject_bbox(kept->model, box);
    }
    const BoundingBox near_box = box.inflated(wider);
    Polygons          near     = ClipperUtils::clip_clipper_polygons_with_subject_bbox(placeable, near_box);
    if (near.empty())
        return {};
    // Within the box exactly: the clip above keeps the far corners of an area whose edge crosses the box, and the
    // slices near them would be taken in for nothing.
    if (! near_box.contains(get_extents(near))) {
        near = intersection(near, Polygons{near_box.polygon()});
        if (near.empty())
            return {};
    }
    // No farther than the XY distance from the top of the model the branch rests on, all round: the areas are widened
    // by the least XY distance with mitered corners, as the collision by the XY distance, which reach out farther at a
    // sharp edge of the model. The slices farther than that from the areas do not matter.
    const BoundingBox slice_box = get_extents(near).inflated(wider + config.xy_distance);
    const Layer      &layer     = *object.get_layer(int(top));
    const float       xy        = float(config.xy_distance);
    const auto        widened   = [&layer, xy](const size_t i) {
        return offset(layer.lslices[i], xy, jtRound, scaled<double>(0.005));
    };
    const auto        near_to   = [&layer](const size_t i, const BoundingBox &around) {
        return i >= layer.lslices_bboxes.size() || layer.lslices_bboxes[i].overlap(around);
    };
    const auto        extents_of = [&layer](const size_t i) {
        return i < layer.lslices_bboxes.size() ? layer.lslices_bboxes[i] : get_extents(layer.lslices[i].contour);
    };
    // The part of an island near the box, see ClipperUtils::clip_clipper_polygons_with_subject_bbox(): none of its
    // holes when none of its contour, as they lie within it, and none of a hole away from the box, as it is clipped to
    // nothing.
    const auto        part_of   = [&layer](const size_t i, const BoundingBox &around) {
        Polygons part;
        if (Polygon contour = ClipperUtils::clip_clipper_polygon_with_subject_bbox(layer.lslices[i].contour, around);
            ! contour.empty()) {
            part.emplace_back(std::move(contour));
            for (const Polygon &hole : layer.lslices[i].holes)
                if (get_extents(hole).overlap(around))
                    if (Polygon clipped = ClipperUtils::clip_clipper_polygon_with_subject_bbox(hole, around);
                        ! clipped.empty())
                        part.emplace_back(std::move(clipped));
        }
        return part;
    };
    const auto        widen_near = [wider](const Polygons &areas) {
        return wider > 0 ? offset(areas, float(wider), jtRound, scaled<double>(0.005)) : areas;
    };
    Polygons slices;
    if (cache == nullptr) {
        for (size_t i = 0; i < layer.lslices.size(); ++ i)
            if (near_to(i, slice_box)) {
                std::optional<Polygons> part =
                    organic_widen_part(layer.lslices[i], extents_of(i), part_of(i, slice_box), slice_box, xy);
                append(slices, part ? std::move(*part) : widened(i));
            }
        return intersection(widen_near(near), slices);
    }
    if (cache->islands.size() < object.layer_count())
        cache->resize(cache->layers.size(), object.layer_count());
    std::vector<Polygons> &reach       = cache->islands[top];
    std::vector<bool>     &known       = cache->island_known[top];
    std::vector<bool>     &far_counted = cache->island_far_counted[top];
    std::vector<bool>     &whole_drops = cache->island_whole_drops[top];
    if (known.size() != layer.lslices.size()) {
        reach.assign(layer.lslices.size(), Polygons());
        known.assign(layer.lslices.size(), false);
        far_counted.assign(layer.lslices.size(), false);
        whole_drops.assign(layer.lslices.size(), false);
    }
    // What finding it near the box goes through, in points: the areas near the box, and the islands of the slices near
    // them, or what of each is kept, clipped to them.
    const BoundingBox                        near_extents = get_extents(near).inflated(wider + SCALED_EPSILON);
    std::vector<std::pair<size_t, Polygons>> parts;
    size_t                                   points = count_points(near);
    for (size_t i = 0; i < layer.lslices.size(); ++ i)
        if (near_to(i, slice_box)) {
            if (known[i]) {
                // What of a kept island is clipped to them counts in points of the island, as the parts do.
                Polygons part = ClipperUtils::clip_clipper_polygons_with_subject_bbox(reach[i], near_extents);
                points += count_points(part) * count_points(layer.lslices[i]) /
                    std::max<size_t>(1, count_points(reach[i]));
                append(slices, std::move(part));
            } else {
                Polygons part = part_of(i, slice_box);
                points += count_points(part);
                parts.emplace_back(i, std::move(part));
            }
        }
    // The model under all the areas is found once finding it near the boxes asked for has gone through as many points
    // as finding it all at once does, the areas and the parts of the islands near them, or near a box half as many:
    // what it costs then is no more than twice what finding it only near the boxes, or only all at once, would. So
    // finding it near the boxes goes through about as many points at most as finding it all at once is counted to, and
    // a box more: the cuts and the islands widened whole count, not the checks of an island whole, see below, which go
    // through no more than twice the points of a cut. Finding it all at once goes through about as many: more where it
    // widens whole an island not kept, no cut of which by the box around the areas is widened as it is, or cuts one
    // farther out that no box asked for cut so, which it does not count; fewer where a ring of points counted is not
    // cut. Where it is found does not change what is found, but by rounding and for slivers, see
    // OrganicModelUnderCache.
    const auto around_areas = [&placeable, wider, &config] {
        return get_extents(placeable).inflated(wider + config.xy_distance);
    };
    // An island within the box around all the areas is all of it, the part of one crossing it is clipped to it; the
    // parts, kept from counting them in this call for finding the model under all the areas.
    std::vector<std::pair<size_t, Polygons>> around_parts;
    BoundingBox                              around;
    const auto                               within = [&layer, &around](const size_t i) {
        return i < layer.lslices_bboxes.size() && around.contains(layer.lslices_bboxes[i]);
    };
    const bool counted = kept->points == 0;
    if (counted) {
        around       = around_areas();
        kept->points = count_points(placeable);
        for (size_t i = 0; i < layer.lslices.size(); ++ i)
            if (! near_to(i, around))
                continue;
            else if (within(i))
                kept->points += count_points(layer.lslices[i]);
            else {
                Polygons part = part_of(i, around);
                kept->points += count_points(part);
                around_parts.emplace_back(i, std::move(part));
            }
    }
    kept->spent += points;
    if (2 * points < kept->points && kept->spent < kept->points) {
        // An island of which the areas take in half the points or more is widened whole, once, kept and clipped to
        // them; of one not kept yet that they take in less of, only the part near them is widened, each time it is
        // asked for, but where the island is to be widened whole, see organic_widen_part(): it is kept then too, and
        // what is spent counts all its points. Where only the cut by the box as much larger as the XY distance is
        // widened, what is spent counts all its points past the part; where that cut takes in half the points of the
        // island or more, the island is widened whole and kept as well, but where that would not keep it as it is, see
        // organic_widens_cut_as_it_is(), as of a sliver it drops all of, found once. Else, the first time, what finding
        // the model all at once goes through counts the points of the island as much farther out than the box around
        // all the areas, which it may cut that far out too: no fewer than it goes through, so it may be found all at
        // once that many points later. Known only once cut, past the test above, they count before the next box is
        // asked for.
        std::optional<BoundingBox> all;
        const auto                 around_all = [&all, &around_areas]() -> const BoundingBox & {
            if (! all)
                all = around_areas();
            return *all;
        };
        for (auto &[i, part] : parts) {
            const size_t part_points   = count_points(part);
            const size_t island_points = count_points(layer.lslices[i]);
            if (2 * part_points < island_points) {
                size_t                  far_points = 0;
                std::optional<Polygons> near_part =
                    organic_widen_part(layer.lslices[i], extents_of(i), part, slice_box, xy, &far_points);
                if (near_part && far_points > 0) {
                    kept->spent += far_points - std::min(far_points, part_points);
                    if (2 * far_points >= island_points && ! whole_drops[i]) {
                        if (organic_widens_cut_as_it_is(to_polygons(layer.lslices[i]), xy))
                            near_part.reset();
                        else
                            whole_drops[i] = true;
                    }
                    if (near_part && ! far_counted[i]) {
                        far_counted[i] = true;
                        if (! around_all().contains(extents_of(i))) {
                            const size_t farther =
                                count_points(part_of(i, around_all().inflated(coord_t(std::ceil(xy)))));
                            kept->points += farther - std::min(farther, count_points(part_of(i, around_all())));
                        }
                    }
                }
                if (near_part) {
                    append(slices, std::move(*near_part));
                    continue;
                }
                kept->spent += island_points - part_points;
            }
            reach[i] = widened(i);
            known[i] = true;
            append(slices, ClipperUtils::clip_clipper_polygons_with_subject_bbox(reach[i], near_extents));
        }
        return intersection(widen_near(near), slices);
    }
    // All the areas widened, and the parts of the islands near them widened, or the islands kept.
    if (! counted) {
        around = around_areas();
        for (size_t i = 0; i < layer.lslices.size(); ++ i)
            if (near_to(i, around) && ! known[i] && ! within(i))
                around_parts.emplace_back(i, part_of(i, around));
    }
    Polygons islands;
    for (size_t i = 0, next = 0; i < layer.lslices.size(); ++ i)
        if (near_to(i, around)) {
            const bool crossing = next < around_parts.size() && around_parts[next].first == i;
            if (known[i])
                append(islands, std::move(reach[i]));
            else if (std::optional<Polygons> part = crossing ?
                         organic_widen_part(layer.lslices[i], extents_of(i), around_parts[next].second, around, xy) :
                         std::nullopt;
                     part)
                append(islands, std::move(*part));
            else
                append(islands, widened(i));
            next += crossing;
        }
    kept->model = intersection(widen_near(placeable), islands);
    kept->found = true;
    // The islands of that layer are asked for no more.
    cache->islands[top]        = std::vector<Polygons>();
    cache->island_known[top]   = std::vector<bool>();
    cache->island_far_counted[top] = std::vector<bool>();
    cache->island_whole_drops[top] = std::vector<bool>();
    return ClipperUtils::clip_clipper_polygons_with_subject_bbox(kept->model, box);
}

Polygons organic_model_under_contact(const PrintObject &object, const TreeModelVolumes &volumes,
    const TreeSupportSettings &config, const size_t layer_idx, const BoundingBox &box, const Polygons &contact,
    OrganicModelUnderCache *cache)
{
    const Polygons near = ClipperUtils::clip_clipper_polygons_with_subject_bbox(contact, box);
    return near.empty() || layer_idx == 0 ? Polygons() :
        intersection(near, organic_model_under(object, volumes, config, layer_idx - 1, box, cache));
}

// What of polygons lies in box, united. Outlines only cut at it, see organic_outlines_into_box(), may turn over, which
// offset() takes for holes.
static Polygons organic_in_box(const std::initializer_list<const Polygons*> &polygons, const BoundingBox &box)
{
    Polygons near;
    for (const Polygons *some : polygons)
        append(near, organic_outlines_into_box(*some, box));
    return near.empty() ? Polygons() : intersection(near, Polygons{ box.polygon() });
}

// Boxes that hold polygons, to look only at what lies within margin of them: those of islands so near each other that
// one box around them, grown by margin, is no larger than theirs together are joined, and one at least two centimetres
// and eight times margin wide is split into parts no narrower than half of that, to be looked at side by side.
static std::vector<BoundingBox> organic_boxes_around(const Polygons &polygons, const coord_t margin)
{
    const auto grown_area = [margin](const BoundingBox &box) {
        const Vec2d size = box.inflated(margin).size().cast<double>();
        return size.x() * size.y();
    };
    std::vector<BoundingBox> boxes;
    for (const Polygon &outline : polygons) {
        BoundingBox box = get_extents(outline);
        for (size_t i = 0; i < boxes.size();) {
            BoundingBox both(box.min.cwiseMin(boxes[i].min), box.max.cwiseMax(boxes[i].max));
            if (grown_area(both) <= grown_area(box) + grown_area(boxes[i])) {
                box = both;
                boxes.erase(boxes.begin() + i);
                i = 0;
            } else
                ++ i;
        }
        boxes.push_back(box);
    }
    std::vector<BoundingBox> parts;
    for (const BoundingBox &box : boxes) {
        const double least = std::max(4. * double(margin), scaled<double>(10.));
        const Vec2d  size  = box.size().cast<double>();
        const int    nx    = std::max(1, int(size.x() / least));
        const int    ny    = std::max(1, int(size.y() / least));
        const auto   at    = [&](const int x, const int y) {
            return Point(box.min.x() + coord_t(size.x() * x / nx), box.min.y() + coord_t(size.y() * y / ny));
        };
        for (int y = 0; y < ny; ++ y)
            for (int x = 0; x < nx; ++ x)
                parts.emplace_back(at(x, y), at(x + 1, y + 1));
    }
    return parts;
}

// The tips under an interface stand apart by Branch Density, and its lowest layer bridges the gaps between them and
// the bodies they merge into, which at fine layers does not print. So the top layers of the bodies near the parts of the
// interface farther than reach from the material below widen going up by the branch angle, by half a line a layer at
// most, the overhang a wall prints over the wall below it, as a wall leaning more curls up at fine layers; over as many
// layers as they need, up to two and a half lines in all, until no part of it hangs. A body widens all around
// under the interface, away from the model and a line and a half away from the other bodies, so that bodies do not
// merge, not even where their beads squish: a hollow body merged over a gap would leave the gap hanging over its inside.
// A tip ends in a flare printed solid, and a wider body in a band around it, printed solid only more than two lines in
// from its outline, see organic_solid_fill(). The flares of tips merge with each other, being solid: kept apart, tips a
// lattice pitch apart would leave the middle of each triangle of them hanging. The layers below widen under the roof
// only: far from it they stay as the branches drew them, however far the body reaches.
void organic_widen_bodies_under_roofs(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model, const std::function<Polygons(size_t, const BoundingBox &)> &model_under,
    const bool limit_growth, const coord_t line_width, const coord_t tip_radius, const coord_t move, const coord_t reach,
    const std::vector<double> &roof_angles, const std::function<void()> &throw_on_cancel,
    const std::vector<Polygons> &base_roofs, const std::vector<double> &base_angles,
    const coord_t first_layer_expansion, const coord_t first_layer_width, const coord_t layer_height,
    const coord_t roof_loop_clip, const coord_t roof_line_width, const bool hollow)
{
    assert(bodies.size() == roofs.size() && bodies.size() == model.size());
    assert(base_roofs.empty() || base_roofs.size() == roofs.size());
    const float  half      = 0.5f * float(line_width);
    const float  lean      = std::min(half, float(move));
    // A body leaning no farther a layer than SCALED_EPSILON, the least widen below tells apart, never widened in steps
    // as far as it leans, and does not widen, as at a branch angle of nought.
    if (lean <= float(SCALED_EPSILON))
        return;
    const float  widest    = 5.f * half;
    // The bodies widen a step at a time, as far as they lean a layer, but where they lean less than a 128th of the
    // widest a layer, by that much, so that they take no more than 128 steps.
    const float  step      = std::max(lean, widest / 128.f);
    const size_t max_steps = size_t(std::ceil(widest / step - EPSILON));
    const float  margin    = float(reach) + widest + float(line_width);
    // The roof lines, or loops, are sampled a quarter of a line apart, so a line between two of them touches what both
    // touch within half a line less half that pitch, and a stretch is to hang no farther than the span between two
    // lines of the base less that much on both sides, so that a point midway still lies within reach, or than half a
    // line where it ends in the air: an end in the air farther out starts or ends a bead there. A stretch of a loop
    // bending away from the line between its ends by more than a line is longer than two lines, and hangs.
    const double pitch  = 0.25 * double(line_width);
    const double touch  = 0.5 * (double(line_width) - pitch);
    const double bridge = 2. * (double(reach) - touch);
    const double end    = std::min(0.5 * double(line_width), double(reach) - touch);
    // How far what holds a roof matters to it, see hanging_over.
    const coord_t holds = coord_t(DefaultMiterLimit * std::max(bridge, double(reach))) + line_width + SCALED_EPSILON;
    const auto   widen_under = [&](const size_t above) {
        const Polygons        &roof  = roofs[above];
        const size_t           below = above - 1;
        SupportGeneratorLayer *layer = bodies[below];
        if (throw_on_cancel)
            throw_on_cancel();
        BoundingBox where = get_extents(roof);
        where.offset(coord_t(margin));
        Polygons roofs_below = ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[below], where);
        // How the fill prints the loops of a roof.
        const RoofLoopFill fill = organic_roof_loop_fill(line_width, roof_line_width,
            layer_height > 0 ? double(layer_height) : scaled<double>(layer->height), roof_loop_clip);
        // What of a roof printed in loops the fill prints nothing of, see organic_roof_silent(), is not held, and holds
        // nothing of the roof over it either: the bodies widen under that as under a roof over nothing.
        if (roof_angles.empty() && ! roofs_below.empty()) {
            // The roof below but what a base interface prints, in lines.
            Polygons in_loops = roofs_below;
            if (! base_angles.empty() && ! base_roofs.empty() && ! base_roofs[below].empty())
                in_loops = diff(in_loops, base_roofs[below]);
            if (const Polygons silent = organic_roof_silent(in_loops, line_width, fill); ! silent.empty())
                roofs_below = diff(roofs_below, silent);
        }
        // The part of the roof a base interface prints, in lines, and the rest of it.
        const bool     based = ! base_angles.empty() && ! base_roofs.empty() && ! base_roofs[above].empty();
        const Polygons lined = based ? intersection(roof, base_roofs[above]) : Polygons();
        const Polygons other = based ? diff(roof, base_roofs[above]) : roof;
        // The loops of a roof printed in loops, and the parts of it too narrow for one, found once it hangs somewhere,
        // see organic_roof_loops().
        std::optional<Polygons> loops, narrow;
        // Boxes that hold the roof with a line round it, and how far from them what holds it matters: a mitered corner
        // of what grows by half a bridge and back, or by reach, and an opening by half a line, see held_by.
        std::vector<BoundingBox> roof_boxes = organic_boxes_around(roof, holds);
        for (BoundingBox &box : roof_boxes)
            box.offset(double(line_width));
        // What hangs of the roof over the bodies and the roofs below it, held_in telling what of them lies in a box:
        // the stretches of its lines along them, see organic_hanging_roof_stretches(), or of its loops, see
        // organic_hanging_roof_loop_stretches(), and of the parts too narrow for a loop that a loop the fill prints
        // passes over what lies farther than reach from what holds it. A layer may hold many bodies far from the roof.
        const auto hanging_over = [&](const auto &held_in) {
            std::vector<Polygons> held(roof_boxes.size()), touched_in(roof_boxes.size());
            tbb::parallel_for(size_t(0), roof_boxes.size(), [&](const size_t k) {
                held[k] = held_in(roof_boxes[k].inflated(double(holds)));
                // A line running along a gap between them narrower than a bridge passes over neither, though it touches
                // them, and one across it bridges it: the gap is not touched, so that the bodies close it under such a
                // line.
                Polygons reached, gaps;
                tbb::parallel_invoke([&] { reached = offset(held[k], float(touch)); },
                    [&] { gaps = diff(closing(held[k], float(0.5 * bridge)), held[k]); });
                const Polygons touched_here = diff(reached, gaps);
                touched_in[k] = organic_in_box({ &touched_here }, roof_boxes[k]);
            });
            Polygons touched;
            for (Polygons &part : touched_in)
                append(touched, std::move(part));
            std::vector<RoofStretch> found;
            if (! lined.empty())
                found = organic_hanging_roof_stretches(lined, touched, base_angles, pitch, bridge, end,
                    double(tip_radius));
            if (! roof_angles.empty())
                append(found, organic_hanging_roof_stretches(other, touched, roof_angles, pitch, bridge, end,
                    double(tip_radius)));
            else if (! diff(other, touched).empty()) {
                if (! loops) {
                    // Nothing of an island the fill prints nothing of is held, see organic_roof_islands().
                    const Polygons printed = organic_roof_islands(other, fill).printed;
                    loops = organic_roof_loops(printed, pitch);
                    // A part narrower than a line gets no loop, though the fill may print one there, see
                    // organic_roof_narrow_loops(), held as the others: where one passes over it, it is held point by
                    // point as well, as the lines of a roof are not known, every point of it within reach; where none
                    // does, the fill prints nothing of it, see organic_roof_silent(), and nothing of it is held.
                    narrow = organic_roof_narrow(printed, line_width);
                    Polygons through = organic_roof_narrow_loops(printed, *narrow, fill);
                    narrow = organic_roof_narrow_printed(*narrow, through, fill);
                    append(*loops, std::move(through));
                }
                append(found, organic_hanging_roof_loop_stretches(diff_loops_pl(*loops, touched), touched, bridge,
                    end, double(tip_radius), double(line_width)));
            }
            Polylines stretches;
            for (RoofStretch &stretch : found)
                stretches.push_back(std::move(stretch.along));
            Polygons hanging = offset(stretches, float(touch));
            if (narrow && ! narrow->empty()) {
                tbb::parallel_for(size_t(0), roof_boxes.size(), [&](const size_t k) {
                    held[k] = offset(held[k], float(reach));
                    held[k] = organic_in_box({ &held[k] }, roof_boxes[k]);
                });
                Polygons in_reach;
                for (Polygons &part : held)
                    append(in_reach, std::move(part));
                append(hanging, diff(*narrow, in_reach));
            }
            return hanging;
        };
        const Polygons bodies_near = ClipperUtils::clip_clipper_polygons_with_subject_bbox(layer->polygons, where);
        const auto     as_they_are = [&](const BoundingBox &box) {
            return organic_in_box({ &bodies_near, &roofs_below }, box);
        };
        Polygons       hanging     = hanging_over(as_they_are);
        // The model under a bottom interface holds it as the bodies do, and the raft its contact. They take time to
        // find, so they are asked for only where the roof hangs without them.
        if (! hanging.empty() && model_under)
            if (Polygons under = model_under(below, where); ! under.empty()) {
                append(roofs_below, std::move(under));
                hanging = hanging_over(as_they_are);
            }
        if (hanging.empty())
            return;
        // The bodies near the hanging interface widen, the others stay as they are.
        NearPolygons          hanging_near;
        hanging_near.append(hanging);
        hanging_near.grow = margin;
        std::vector<Polygons> shapes;
        std::vector<bool>     tip;
        Polygons              fixed;
        std::vector<Polygons> islands;
        for (ExPolygon &island : union_ex(layer->polygons))
            if (get_extents(island.contour).overlap(where))
                islands.emplace_back(to_polygons(std::move(island)));
        enum class Island : char { Fixed, Body, Tip };
        std::vector<Island> kinds(islands.size(), Island::Fixed);
        // As offset() takes what hangs, without hairs, see offset_input().
        const Polygons      hanging_taken = offset_input(hanging, margin);
        tbb::parallel_for(size_t(0), islands.size(), [&](const size_t i) {
            // Grown a little less than asked, an island beside what hangs mostly meets it: far cheaper to tell than by
            // growing what hangs near it.
            const Polygons    grown = offset(islands[i], 0.98f * margin, jtRound, scaled<double>(0.005));
            const BoundingBox box   = get_extents(grown).inflated(SCALED_EPSILON);
            // A tip is no wider than its diameter and a line.
            if (! intersection(grown, organic_outlines_into_box(hanging_taken, box)).empty() ||
                hanging_near.touch(islands[i]))
                kinds[i] = organic_inset_leaves_some(islands[i], float(tip_radius) + half) ? Island::Body : Island::Tip;
        });
        for (size_t i = 0; i < islands.size(); ++ i)
            if (kinds[i] == Island::Fixed) {
                append(fixed, std::move(islands[i]));
            } else {
                tip.push_back(kinds[i] == Island::Tip);
                shapes.emplace_back(std::move(islands[i]));
            }
        if (shapes.empty())
            return;
        const float    apart = float(line_width) + half;
        const Polygons room  = diff(offset(roof, half), union_(model[below], offset(fixed, apart)));
        std::vector<std::vector<Polygons>> steps{ shapes };
        // What of the bodies goes down to the layers below: of those that widen and of the tips, what lies under the
        // roof and as far beyond the bands as a body may grow over the layers of a flare, half a line a layer or the
        // move where that is more, and a line. A body going up mostly grows, so taken down whole it would widen the
        // layers below far from the roof as well, for nothing. What of the layers lies farther out than a step reaches
        // from there does not matter.
        const float    grown_by     = widest * std::max(half, float(move)) / lean;
        const Polygons near_roof    = offset(roof, half + float(line_width) + grown_by);
        const Polygons within_steps = offset(near_roof, widest + 2.f * float(line_width));
        // Of each of the steps, what of its bodies goes down; of how many steps that is found for each of the bodies;
        // and which of them some step widens.
        std::vector<std::vector<Polygons>> going_down;
        std::vector<size_t>                num_found(shapes.size(), 0);
        std::vector<char>                  widens(shapes.size(), 0);
        // A step more: each body keeps away from the others as they are now, so they widen in turn, but near where the
        // roof still hangs: a roof line along the gap between two bodies passes over neither, and their bands, printed
        // solid, close the gap under it, as the flares of tips merge.
        const auto widen = [&]() {
            if (throw_on_cancel)
                throw_on_cancel();
            const Polygons           hangs = offset(hanging, apart);
            const size_t             count = shapes.size();
            std::vector<BoundingBox> boxes(count);
            for (size_t i = 0; i < count; ++ i)
                boxes[i] = get_extents(shapes[i]);
            const std::vector<BoundingBox> old_boxes = boxes;
            // A body keeps away from those before it as widened and from those after it as they were, see steps. It
            // waits for those before it that may come near once widened, by a mitered corner at most, and the bodies
            // waiting for none of each other widen side by side.
            const coord_t                    farthest = coord_t(DefaultMiterLimit * step) + SCALED_EPSILON;
            std::vector<std::vector<size_t>> before(count), waves;
            std::vector<size_t>              wave(count, 0);
            std::vector<BoundingBox>         reaches(count);
            for (size_t i = 0; i < count; ++ i) {
                reaches[i] = boxes[i].inflated(coord_t(step + apart));
                for (size_t j = 0; j < i; ++ j)
                    if (! (tip[i] && tip[j]) && boxes[j].inflated(farthest).overlap(reaches[i])) {
                        before[i].push_back(j);
                        wave[i] = std::max(wave[i], wave[j] + 1);
                    }
                waves.resize(std::max(waves.size(), wave[i] + 1));
                waves[wave[i]].push_back(i);
            }
            // The room taken by the bodies a body keeps away from, found once for the many tips beside the same ones.
            struct Taken {
                Polygons others, room;
            };
            std::map<std::vector<const Polygons*>, Taken> taken;
            std::vector<char>                             wider(count, 0);
            const std::vector<Polygons>                  &was = steps.back();
            for (const std::vector<size_t> &bodies_now : waves) {
                std::vector<const Taken*> beside;
                std::vector<Taken*>       missing;
                for (const size_t i : bodies_now) {
                    std::vector<const Polygons*> others;
                    for (const size_t j : before[i])
                        if (boxes[j].overlap(reaches[i]))
                            others.push_back(wider[j] ? &shapes[j] : &was[j]);
                    for (size_t j = i + 1; j < count; ++ j)
                        if (! (tip[i] && tip[j]) && old_boxes[j].overlap(reaches[i]))
                            others.push_back(&was[j]);
                    const auto [it, inserted] = taken.try_emplace(std::move(others));
                    if (inserted && ! it->first.empty()) {
                        for (const Polygons *other : it->first)
                            append(it->second.others, *other);
                        missing.push_back(&it->second);
                    }
                    beside.push_back(&it->second);
                }
                tbb::parallel_for(size_t(0), missing.size(), [&](const size_t k) {
                    missing[k]->room = diff(offset(missing[k]->others, apart), hangs);
                });
                tbb::parallel_for(size_t(0), bodies_now.size(), [&](const size_t k) {
                    const size_t   i     = bodies_now[k];
                    // A body widens all around, so that its band is as wide as a step everywhere, not a sliver no bead
                    // prints.
                    const Polygons grown = diff(intersection(offset(shapes[i], step), room), beside[k]->room);
                    if (diff(grown, offset(shapes[i], float(SCALED_EPSILON))).empty())
                        return;
                    shapes[i] = union_(shapes[i], grown);
                    boxes[i]  = get_extents(shapes[i]);
                    wider[i]  = 1;
                });
            }
            if (std::none_of(wider.begin(), wider.end(), [](const char w) { return w != 0; }))
                return false;
            for (size_t i = 0; i < count; ++ i)
                widens[i] |= wider[i];
            steps.push_back(shapes);
            return true;
        };
        // What of the bodies is a line wide holds the roof: it prints walls or a bead as wide as it is, where a
        // narrower part may print a bead narrower than a line or none, see organic_body_middles().
        const auto held_by = [half](const Polygons &held) {
            return opening(held, half, jtRound, scaled<double>(0.005));
        };
        // The bodies far from where the roof hangs hold what of it lies over them all along: held by the bodies that
        // widen alone, it would hang, and keep them widening to the widest. They are islands apart from the bodies that
        // widen, which keep out of the room around them, so opened on their own they hold what the whole layer would.
        const Polygons held_far = held_by(ClipperUtils::clip_clipper_polygons_with_subject_bbox(fixed, where));
        while (steps.size() <= max_steps && ! hanging.empty() && widen()) {
            std::vector<BoundingBox> boxes;
            for (const Polygons &shape : shapes)
                boxes.push_back(get_extents(shape));
            hanging = hanging_over([&](const BoundingBox &box) {
                Polygons near;
                for (size_t i = 0; i < shapes.size(); ++ i)
                    if (boxes[i].overlap(box))
                        append(near, box.contains(boxes[i].min) && box.contains(boxes[i].max) ? shapes[i] :
                            organic_in_box({ &shapes[i] }, box));
                const Polygons held = held_by(near);
                return organic_in_box({ &held, &held_far, &roofs_below }, box);
            });
        }
        // The layer m layers below the interface takes what goes down of the bodies as many steps narrower as they lean
        // over m layers, each standing on the one below it, and no farther from the bodies of that layer than its
        // steps, as a leaning body moves away from under them; with steps wider than the lean, the flare goes down in
        // stairs a step wide, no narrower than it would be.
        // With limit_growth, what a layer adds keeps within half a line, or the move where that is more, of what its
        // body stands on: the bodies of the layer below as widened, its roofs, and the model under it where the support
        // may rest on it, as a body grows going up; a body standing on none of them, or with no layer right below it,
        // widens as it is. A piece of a body narrower than half a line, a sliver as a cut leaves along another, prints
        // nothing, see organic_body_middles(), nor does one narrower than a line in a filled base, whose fill keeps
        // half a line in from its outline: it is no such body, nor is a body standing on such pieces only, and it holds
        // up nothing of the layer above, nor does such a piece the model leaves of the flare on the layer below. On the
        // bed the first layer grows by first_layer_expansion and prints in
        // lines of its own, the sheath of a piece half of one in from its outline, see generate_raft_base() and
        // fill_expolygons_with_sheath_generate_paths(): a piece of it prints where that grown outline leaves room for a
        // line. The model of the collision is no footing: it holds the gaps around the model and the support blockers.
        // The side a body leans to moves by the lean already, so that it gains that much less a layer.
        const float beyond         = std::max(half, float(move)) + float(SCALED_EPSILON);
        const float least          = hollow ? 0.5f * half : half;
        const auto  prints_nothing = [least](const Polygons &piece) {
            return ! organic_inset_leaves_some(piece, least);
        };
        // What the steps add to the layers below the interface, a layer each going down, and what of it each of the
        // bodies adds; and whether the model, or how far a layer may widen, leaves a piece of what they add apart from
        // the bodies.
        using Flares = std::vector<std::vector<Polygons>>;
        const auto dry_run = [&](std::vector<Polygons> &adds, Flares &flares) {
            bool apart = false;
            const size_t num_steps = steps.size() - 1;
            const auto   state     = [num_steps, lean, step](const size_t m) {
                return num_steps - std::min(num_steps, step > lean ? size_t(double(m) * lean / step) : m);
            };
            going_down.resize(steps.size(), std::vector<Polygons>(shapes.size()));
            tbb::parallel_for(size_t(0), shapes.size(), [&](const size_t i) {
                if (tip[i] || widens[i])
                    for (size_t &s = num_found[i]; s < steps.size(); ++ s)
                        going_down[s][i] = intersection_clipped(steps[s][i], near_roof);
            });
            BoundingBox  flared;
            for (const Polygons &shape : going_down.back())
                flared.merge(get_extents(shape));
            flared.offset(coord_t(widest + float(line_width)));
            size_t num_layers = 0;
            for (; state(num_layers) > 0 && num_layers <= below; ++ num_layers)
                if (const size_t m = num_layers; bodies[below - m] == nullptr ||
                    (m > 0 && std::abs(bodies[below - m]->print_z - bodies[below - m + 1]->bottom_z) > EPSILON))
                    break;
            adds.assign(num_layers, Polygons());
            flares.assign(num_layers, std::vector<Polygons>(shapes.size()));
            // The layer below that limits how far a layer may widen.
            const auto base_of = [&](const size_t m) {
                const SupportGeneratorLayer *base = limit_growth && below - m > 0 ? bodies[below - m - 1] : nullptr;
                return base != nullptr && std::abs(base->print_z - bodies[below - m]->bottom_z) <= EPSILON ?
                    base : nullptr;
            };
            // On the bed the pieces below grow together, see below.
            const auto on_bed = [&](const SupportGeneratorLayer &base) {
                return base.bottom_z < EPSILON && first_layer_expansion > 0;
            };
            // What of each layer does not hang on the flare of the one below, found for all of them side by side.
            struct Bodies {
                NearPolygons          own, model_near;
                Polygons              below_near;
                // The bodies, whether each prints, and each widened as far as it may, with the box of them all.
                std::vector<Polygons> pieces, spread;
                std::vector<char>     prints;
                BoundingBox           box;
                // The bodies below, and whether each prints.
                std::vector<Polygons> laid;
                std::vector<char>     laid_prints;
            };
            const auto split = [](const Polygons &polygons, std::vector<Polygons> &out) {
                for (ExPolygon &body : union_ex(polygons))
                    out.emplace_back(to_polygons(std::move(body)));
            };
            std::vector<Bodies> layers(num_layers);
            tbb::parallel_for(size_t(0), num_layers, [&](const size_t m) {
                if (throw_on_cancel)
                    throw_on_cancel();
                Bodies &here = layers[m];
                here.own.append(intersection(
                    ClipperUtils::clip_clipper_polygons_with_subject_bbox(bodies[below - m]->polygons, flared),
                    within_steps));
                if (here.own.polygons.empty())
                    return;
                here.model_near.append(
                    ClipperUtils::clip_clipper_polygons_with_subject_bbox(model[below - m], flared));
                const SupportGeneratorLayer *base = base_of(m);
                if (base == nullptr)
                    return;
                // Each body widened as far as it may, with mitered corners, which reach out farther than the
                // steps. What lies farther from them than that and beyond does not matter.
                const float out = float(state(m)) * step + float(SCALED_EPSILON);
                split(here.own.polygons, here.pieces);
                here.spread.resize(here.pieces.size());
                here.prints.resize(here.pieces.size());
                tbb::parallel_for(size_t(0), here.pieces.size(), [&](const size_t j) {
                    here.spread[j] = offset(here.pieces[j], out);
                    here.prints[j] = ! prints_nothing(here.pieces[j]);
                });
                for (const Polygons &widened : here.spread)
                    here.box.merge(get_extents(widened));
                here.box.offset(coord_t(beyond));
                here.below_near = ClipperUtils::clip_clipper_polygons_with_subject_bbox(base->polygons,
                    here.box.inflated(line_width));
                split(here.below_near, here.laid);
                here.laid_prints.resize(here.laid.size());
                if (! on_bed(*base))
                    tbb::parallel_for(size_t(0), here.laid.size(), [&](const size_t j) {
                        here.laid_prints[j] = ! prints_nothing(here.laid[j]);
                    });
            });
            // Going up, each layer standing on the one below as widened.
            for (size_t m = num_layers; m -- > 0;) {
                if (throw_on_cancel)
                    throw_on_cancel();
                Bodies &here = layers[m];
                if (here.own.polygons.empty())
                    continue;
                Polygons within;
                if (const SupportGeneratorLayer *base = base_of(m); base != nullptr) {
                    // What lies below, and of it what prints: the bodies below and their flare but the pieces of
                    // them that print nothing, the bodies cut by a box a line larger, so that the cut leaves no such
                    // piece within the box of a body that prints.
                    const BoundingBox &box = here.box;
                    const Polygons     flare_below = m + 1 < num_layers ? adds[m + 1] : Polygons();
                    // On the bed the pieces grow together, kept off the model and the gap round it, as
                    // generate_raft_base() grows them, and a piece prints where that leaves room for a line.
                    const bool   bed = on_bed(*base);
                    NearPolygons flange;
                    if (bed) {
                        const coord_t  first_line = first_layer_width > 0 ? first_layer_width : line_width;
                        const Polygons room       = ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                            model[below - m - 1], box.inflated(line_width + first_layer_expansion));
                        const Polygons grown      =
                            diff(offset(union_(here.below_near, flare_below), float(first_layer_expansion)), room);
                        flange.append(opening(grown, 0.5f * float(first_line)));
                    }
                    // The bodies and the flare apart: a sliver beside the flare is no part of it, for all that they
                    // touch.
                    const size_t num_bodies = here.laid.size();
                    split(flare_below, here.laid);
                    here.laid_prints.resize(here.laid.size());
                    tbb::parallel_for(bed ? 0 : num_bodies, here.laid.size(), [&](const size_t j) {
                        here.laid_prints[j] = bed ? flange.touch(here.laid[j]) : ! prints_nothing(here.laid[j]);
                    });
                    Polygons footing, under;
                    for (size_t j = 0; j < here.laid.size(); ++ j) {
                        if (here.laid_prints[j])
                            append(footing, here.laid[j]);
                        append(under, std::move(here.laid[j]));
                    }
                    append(footing, ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[below - m - 1], box));
                    if (model_under)
                        append(footing, model_under(below - m - 1, box));
                    footing = union_(footing);
                    // A body standing on none of them widens as it is, but not one standing on a piece that prints
                    // nothing, nor a piece that prints nothing: the layer widens near them only as far as what prints
                    // below reaches.
                    std::vector<char> stands(here.pieces.size(), 1);
                    Polygons          reached;
                    tbb::parallel_invoke(
                        [&] {
                            NearPolygons under_near;
                            under_near.append(union_(footing, under));
                            tbb::parallel_for(size_t(0), here.pieces.size(), [&](const size_t j) {
                                if (here.prints[j])
                                    stands[j] = under_near.touch(here.pieces[j]);
                            });
                        },
                        [&] { reached = offset(footing, beyond, jtRound, scaled<double>(0.005)); });
                    Polygons standing, floating, printed;
                    for (size_t j = 0; j < here.pieces.size(); ++ j) {
                        append(stands[j] ? standing : floating, std::move(here.spread[j]));
                        if (here.prints[j])
                            append(printed, std::move(here.pieces[j]));
                    }
                    within = union_(printed, intersection(standing, reached));
                    within = union_(within, floating);
                } else
                    within = offset(here.own.polygons, float(state(m)) * step + float(SCALED_EPSILON));
                NearPolygons within_near;
                within_near.append(std::move(within));
                // Each body is cut only against what lies within its box, see
                // ClipperUtils::clip_clipper_polygons_with_subject_bbox(): cut against the whole layer, the many bodies
                // near a wide roof took most of the time of widening under it.
                std::vector<char> cut_off(shapes.size(), 0);
                tbb::parallel_for(size_t(0), shapes.size(), [&](const size_t i) {
                    const Polygons   &grown = going_down[state(m)][i];
                    if (grown.empty())
                        return;
                    const BoundingBox box   = get_extents(grown).inflated(SCALED_EPSILON);
                    const auto        clip  = [&box](const NearPolygons &polygons) {
                        return ClipperUtils::clip_clipper_polygons_with_subject_bbox(polygons.around({ box }), box);
                    };
                    std::vector<Polygons> parts;
                    for (ExPolygon &part : intersection_ex(diff(grown, clip(here.model_near)), clip(within_near)))
                        parts.emplace_back(to_polygons(std::move(part)));
                    // A piece the cut leaves apart from the bodies of that layer would stand on nothing. The outlines
                    // of the bodies come near few of the pieces, and only those are clipped with them.
                    std::vector<char> on_body(parts.size());
                    tbb::parallel_for(size_t(0), parts.size(),
                        [&](const size_t k) { on_body[k] = here.own.touch(parts[k]); });
                    for (size_t k = 0; k < parts.size(); ++ k)
                        if (on_body[k])
                            append(flares[m][i], std::move(parts[k]));
                        else
                            cut_off[i] = 1;
                });
                for (size_t i = 0; i < shapes.size(); ++ i) {
                    apart = apart || cut_off[i];
                    append(adds[m], flares[m][i]);
                }
            }
            return apart;
        };
        // What of the roof hangs over the top layer, its bodies widened by adds.
        const auto hanging_off = [&](const Polygons &adds) {
            return hanging_over([&](const BoundingBox &box) {
                const Polygons held = held_by(organic_in_box({ &bodies_near, &adds }, box));
                return organic_in_box({ &held, &roofs_below }, box);
            });
        };
        // How much of it hangs over the flare unclipped, which the search below compares with, is found beside the
        // flare.
        std::vector<Polygons> added;
        Flares                flares;
        const bool            search    = limit_growth && hanging.empty();
        double                unclipped = 0.;
        tbb::parallel_invoke([&] { dry_run(added, flares); },
            [&] {
                if (! search)
                    return;
                Polygons widened;
                for (const Polygons &shape : shapes)
                    append(widened, shape);
                unclipped = area(hanging_off(widened));
            });
        // Where the roof then hangs over the bodies more than over the flare unclipped, they widen by a step more,
        // reaching as many layers lower down as the step holds leans, up to the widest, keeping the flare that leaves
        // the least of it hanging, each step paying for itself by a step along 0.01 mm. A step down to a layer a body
        // leans on by the limit gains nothing, and the next one, down to where it stands straight, may carry a step up
        // through it; and a step leaving a piece of the flare apart from its body, cut off by the model or by how far a
        // layer may widen, gains nothing either, while the next one may reach it round the model or from the layers
        // below widened farther. So the search ends only at a step that neither leaves less of the roof hanging than
        // the one before, nor reaches a layer lower down, nor leaves such a piece.
        if (search && ! added.empty()) {
            const double gain  = double(step) * scaled<double>(0.01);
            Polygons     still = hanging_off(added.front());
            double       left  = area(still);
            if (left > gain) {
                std::vector<Polygons> more_added;
                Flares                more_flares;
                size_t                best_steps = steps.size(), last_layers = added.size();
                double                last       = left;
                while (left > unclipped + gain && steps.size() <= max_steps) {
                    hanging = std::move(still);
                    if (! widen())
                        break;
                    const bool apart = dry_run(more_added, more_flares);
                    if (more_added.empty())
                        break;
                    still = hanging_off(more_added.front());
                    const double now    = area(still);
                    const size_t layers = more_added.size();
                    if (now <= left - gain * double(steps.size() - best_steps)) {
                        left       = now;
                        best_steps = steps.size();
                        std::swap(added, more_added);
                        std::swap(flares, more_flares);
                    } else if (now > last - gain && layers == last_layers && ! apart)
                        break;
                    last        = now;
                    last_layers = layers;
                }
            }
        }
        tbb::parallel_for(size_t(0), added.size(), [&](const size_t m) {
            SupportGeneratorLayer *target = bodies[below - m];
            // What of the flare is printed solid: all of that of a tip, and what a body gains.
            tbb::parallel_for(size_t(0), shapes.size(), [&](const size_t i) {
                if (! tip[i])
                    flares[m][i] = diff_clipped(flares[m][i], target->polygons);
            });
            Polygons solid;
            for (Polygons &part : flares[m])
                append(solid, std::move(part));
            tbb::parallel_invoke([&] { target->polygons = union_(target->polygons, added[m]); },
                [&] { target->solid_polygons = union_(target->solid_polygons, solid); });
        });
    };
    // The layers below a roof that its flares may lie on, see dry_run above. The flares stand on the layer below those,
    // and what is asked of the model there may look a layer farther down.
    const auto lean_steps = [lean, step](const size_t m) {
        return step > lean ? size_t(double(m) * lean / step) : m;
    };
    size_t num_layers = 1;
    while (num_layers < bodies.size() && lean_steps(num_layers) < max_steps)
        ++ num_layers;
    // Roofs so far apart that none of them reads or widens what another widens go side by side, those nearer to each
    // other from the top down.
    std::vector<std::vector<size_t>> groups;
    for (size_t above = bodies.size(); above -- > 1;)
        if (! roofs[above].empty() && bodies[above - 1] != nullptr) {
            if (groups.empty() || groups.back().back() - above > num_layers + 2)
                groups.emplace_back();
            groups.back().push_back(above);
        }
    tbb::parallel_for(size_t(0), groups.size(), [&](const size_t i) {
        // A thread waiting for others within a group takes up no other group meanwhile.
        tbb::this_task_arena::isolate([&] {
            for (const size_t above : groups[i])
                widen_under(above);
        });
    });
}

void organic_end_bodies_at_sparse_roofs(const SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &in_contacts, const coord_t line_width, const bool own_filament,
    const std::function<void()> &throw_on_cancel)
{
    assert(bodies.size() == roofs.size() && bodies.size() == in_contacts.size());
    // The outline of a roof prints along its edge, and a third of its width on the outline of the roof below holds it.
    // A body going on up is to stand on a wall of its own, not on the edge of a roof.
    const float roof_step = .65f * float(line_width);
    const float body_step = .1f * float(line_width);
    // What of a layer lies beside its roof, what the contacts and the roof above need of it, and where the body above
    // needs nothing of it.
    struct Cut {
        Polygons beside, needs, held;
    };
    std::vector<Cut> cuts(bodies.size());
    tbb::parallel_for(size_t(0), bodies.size(), [&](const size_t l) {
        const SupportGeneratorLayer *layer = bodies[l];
        if (layer == nullptr || layer->bottom_z < EPSILON || roofs[l].empty())
            return;
        if (throw_on_cancel)
            throw_on_cancel();
        Polygons      &beside = cuts[l].beside;
        const Polygons roof   = offset(union_(roofs[l]), float(SCALED_EPSILON));
        ExPolygons     parts  = diff_ex(layer->polygons, roof);
        std::vector<char> meets(parts.size(), 0);
        tbb::parallel_for(size_t(0), parts.size(), [&](const size_t i) {
            meets[i] = ! intersection(offset(parts[i], float(SCALED_EPSILON)), roof).empty();
        });
        for (size_t i = 0; i < parts.size(); ++ i)
            if (meets[i])
                append(beside, to_polygons(std::move(parts[i])));
        if (beside.empty())
            return;
        // A sliver of a contact a tenth of a line wide or less holds nothing of the model.
        Polygons &needs = cuts[l].needs;
        needs = opening(in_contacts[l], .5f * body_step);
        if (l + 1 < bodies.size()) {
            const Polygons rest = diff(layer->polygons, beside);
            const Polygons held = union_(rest, roof);
            append(needs, diff(roofs[l + 1], offset(held, roof_step)));
            if (bodies[l + 1] != nullptr)
                cuts[l].held = offset(own_filament ? diff(rest, roof) : held, body_step);
        }
    });
    // The runs of layers to cut, each from its lowest layer to the one over it. What a layer needs of the one below
    // depends on what it keeps itself, so each run goes down.
    std::vector<std::pair<size_t, size_t>> runs;
    for (size_t l = bodies.size(); l -- > 0;)
        if (! cuts[l].beside.empty()) {
            if (runs.empty() || runs.back().first != l + 1)
                runs.emplace_back(l, l + 1);
            runs.back().first = l;
        }
    tbb::parallel_for(size_t(0), runs.size(), [&](const size_t run) {
        for (size_t l = runs[run].second; l -- > runs[run].first;) {
            Polygons              &beside = cuts[l].beside;
            Polygons              &needs  = cuts[l].needs;
            SupportGeneratorLayer *layer  = bodies[l];
            if (l + 1 < bodies.size() && bodies[l + 1] != nullptr)
                append(needs, diff(diff(bodies[l + 1]->polygons, roofs[l + 1]), cuts[l].held));
            // The hairs clipping leaves along an outline two layers share need nothing.
            needs  = opening(union_(needs), float(SCALED_EPSILON));
            beside = diff(beside, offset(needs, float(line_width)));
            tbb::parallel_invoke([&] { layer->polygons = diff(layer->polygons, beside); },
                [&] { layer->solid_polygons = diff(layer->solid_polygons, beside); });
        }
    });
}

void organic_cut_base_interface_on_bed(SupportGeneratorLayer &base, SupportGeneratorLayer *interface,
    const SupportGeneratorLayer *contact, const coord_t line_width)
{
    for (const SupportGeneratorLayer *layer : { contact, static_cast<const SupportGeneratorLayer*>(interface) })
        if (layer != nullptr)
            base.polygons = diff(base.polygons, layer->polygons);
    if (interface == nullptr)
        return;
    Polygons thin;
    for (ExPolygon &piece : union_ex(diff(base.polygons, opening(base.polygons, .5f * float(line_width))))) {
        Polygons grown = offset(to_polygons(std::move(piece)), 2.f * float(SCALED_EPSILON));
        if (! intersection(grown, interface->polygons).empty())
            append(thin, std::move(grown));
    }
    if (! thin.empty()) {
        interface->polygons = union_(interface->polygons, thin);
        base.polygons       = diff(base.polygons, thin);
    }
}

// A hollow base leaves the inside of a body open, and what the layer above prints over it bridges it, which at fine
// layers does not print: the lowest layer of a roof, a part printed solid, the flare of a tip merged into the body, the
// walls of branches merging into it going down, or a tree cut short below. So under the parts of a roof farther than
// reach from the material below, the reach a roof line bridges between the lines of the base, and under the beads of the
// rest not touching it, trees grow inside the body, a tree inside a tree: tips on a hexagonal lattice, and more where a
// point of them is still unheld, each a ring narrow enough to hold what is over its middle. Going down, a tree that
// reaches the wall before the bed leans toward it by the branch angle, a wall leaning more curls up at fine layers,
// until it goes into the wall, or goes on down beside a roof or the model barring its way; the others go straight down
// to the bed or onto the material below, merging by the preferred angle. A tree ends once it stands on the material
// below, each bead of it half on it at least, and a leaning one in the wall it goes into, which holds what it printed
// beside it last. A tree going straight down out of the body, where the body splits under it, becomes a part of it. The
// trees inside a body are printed with walls of their own beside its walls, not over them.
std::vector<double> organic_roof_angles(const PrintObject &object, const SupportParameters &params)
{
    switch (object.config().support_interface_pattern.value) {
    case smipConcentric:
    case smipSpiralInset: return {};
    case smipGrid: return { params.base_angle, params.base_angle + 0.5 * M_PI };
    case smipRectilinearInterlaced: return { params.support_interface_angle(0), params.support_interface_angle(1) };
    default:
        // Auto prints the layers of a roof right under the model, with no gap between them, in loops, see
        // SupportParameters::contact_fill_pattern and generate_support_toolpaths().
        if (params.contact_fill_pattern == ipConcentric)
            return {};
        return { params.support_interface_angle(0) };
    }
}

std::vector<double> organic_base_roof_angles(const PrintObject &object, const SupportParameters &params)
{
    // A base interface prints lines in the direction of the interface, see generate_support_toolpaths(), but a roof
    // stack the model cuts short before it gets none.
    if (params.num_top_base_interface_layers == 0 || ! organic_roof_angles(object, params).empty())
        return {};
    return { params.support_interface_angle(0) };
}

// How a part lies to the outlines of what holds it: all of it within a limit of them, or what of it lies farther
// inside them. Neither where that was not shown: some of it may lie outside, or telling took too many cells.
enum class Lies : char { Near, Inside, Neither };

// Tells how part lies to outline, the lines of holding, by the distances of points from it, which differ by no more
// than the points lie apart: outline may leave out the lines farther than limit from the box of the part. That box is
// split into cells as far as needed. A cell is done with once it lies wholly outside the part or within limit of the
// outline. A cell the outline does not cross lies inside holding, or outside, as its center does: one inside is split
// on only if nothing of the part is found farther than limit, to tell whether all of it is Near. left_out are the boxes
// of the outlines missing from holding: nothing near one counts as inside.
static Lies organic_lies_within(const ExPolygon &part, const AABBTreeLines::LinesDistancer<Line> &outline,
    const NearPolygons &holding, const std::vector<BoundingBox> &left_out, const double limit)
{
    // How far a cell reaches from its center.
    const auto reach = [](const Vec2d &low, const Vec2d &high) { return 0.5 * (high - low).norm() + 1.; };
    const auto inside = [&holding, &left_out](const Point &point, const double half) {
        return std::none_of(left_out.begin(), left_out.end(), [&point, half](const BoundingBox &box) {
            return box.inflated(coord_t(half) + 1).contains(point); }) && holding.hold(point);
    };
    const AABBTreeLines::LinesDistancer<Line> edges{ to_lines(part) };
    const BoundingBox                         box     = get_extents(part.contour);
    bool                                      farther = false;
    std::vector<std::pair<Vec2d, Vec2d>>      cells{ { box.min.cast<double>(), box.max.cast<double>() } }, held;
    const auto split = [&cells](const Vec2d &low, const Vec2d &high) {
        const Vec2d center = 0.5 * (low + high);
        cells.emplace_back(low, center);
        cells.emplace_back(Vec2d(center.x(), low.y()), Vec2d(high.x(), center.y()));
        cells.emplace_back(Vec2d(low.x(), center.y()), Vec2d(center.x(), high.y()));
        cells.emplace_back(center, high);
    };
    for (size_t checked = 0; ! cells.empty() || (! farther && ! held.empty());) {
        if (cells.empty()) {
            const auto [low, high] = held.back();
            held.pop_back();
            if (reach(low, high) < 4.)
                return Lies::Inside;
            split(low, high);
            continue;
        }
        if (++ checked > 4096)
            return Lies::Neither;
        const auto [low, high] = cells.back();
        cells.pop_back();
        const Vec2d  center = 0.5 * (low + high);
        const Point  point(coord_t(std::round(center.x())), coord_t(std::round(center.y())));
        const double half = reach(low, high);
        if (edges.distance_from_lines<false>(point) > half && ! part.contains(point))
            continue;
        const double distance = outline.distance_from_lines<false>(point);
        if (distance + half <= limit)
            continue;
        const bool holds = distance > std::min(half, limit) && inside(point, half);
        if (distance > limit) {
            if (! holds)
                return Lies::Neither;
            farther = true;
        }
        if (holds && distance > half)
            held.emplace_back(low, high);
        else if (half < 4.)
            return Lies::Neither;
        else
            split(low, high);
    }
    return farther ? Lies::Inside : Lies::Near;
}

// Parts of a load, and what hangs of each, if any.
struct HangingParts
{
    ExPolygons            parts;
    std::vector<Polygons> hanging;
};

// The parts of a load farther than cover from what holds them, held and grown, the material and the trees of a layer.
// The material of a layer is as large as the layer, so only what lies within reach of a load part is grown, a mitered
// corner reaching DefaultMiterLimit times cover, and only near each part, as all of it grows there, see
// organic_footing_near_box(). Most parts lie within cover of the outline of what offset() grows or inside it, as the
// distances from it show: those are left out, a few units off the edge of its growth. Grown whole for each load, what
// holds a layer of many bodies took most of the time of the trees.
static HangingParts organic_unheld(ExPolygons parts, const float cover, const Polygons &held, const Polygons &grown)
{
    if (parts.empty())
        return {};
    NearPolygons holding;
    holding.append(held);
    holding.append(grown);
    std::vector<BoundingBox> near;
    const auto               find_near = [&parts, cover]() {
        std::vector<BoundingBox> boxes;
        for (const ExPolygon &part : parts)
            boxes.emplace_back(get_extents(part.contour).inflated(
                coord_t(DefaultMiterLimit * cover) + SCALED_EPSILON));
        return boxes;
    };
    const auto turning = [](const Polygon &polygon) {
        const double a = polygon.area();
        return (a > 0.) - (a < 0.);
    };
    // Leaves out the parts that lie within limit of the outlines all over or, where they do not, inside them, see
    // organic_lies_within(). near keeps the boxes of the parts left and of those found inside: what is united near the
    // parts left, and its rounding, does not depend on which are found inside.
    const auto leave_out_held = [&parts, &near](Polygons outlines, const std::vector<BoundingBox> &left_out,
                                    const double limit) {
        NearPolygons holds;
        holds.append(std::move(outlines));
        // By the tiles of the layer the parts lie in, side by side, each by the edges near its parts: a search tree of
        // all the edges of a large layer would take longer than all the rest, on one thread.
        const double                                      tile = scaled<double>(16.);
        std::vector<std::tuple<double, double, size_t>>   order;
        for (size_t i = 0; i < parts.size(); ++ i) {
            const Vec2d center = near[i].center().cast<double>();
            order.emplace_back(std::floor(center.x() / tile), std::floor(center.y() / tile), i);
        }
        std::sort(order.begin(), order.end());
        std::vector<size_t> starts;
        for (size_t k = 0; k < order.size(); ++ k)
            if (k == 0 || std::get<0>(order[k]) != std::get<0>(order[k - 1]) ||
                std::get<1>(order[k]) != std::get<1>(order[k - 1]))
                starts.push_back(k);
        starts.push_back(order.size());
        std::vector<Lies> lies(parts.size());
        tbb::parallel_for(size_t(1), starts.size(), [&](const size_t t) {
            BoundingBox box;
            for (size_t k = starts[t - 1]; k < starts[t]; ++ k)
                box.merge(near[std::get<2>(order[k])]);
            Lines edges;
            for (size_t k = 0; k < holds.polygons.size(); ++ k)
                if (holds.boxes[k].overlap(box))
                    append_edges_near(edges, holds.polygons[k], box);
            const AABBTreeLines::LinesDistancer<Line> outline{ std::move(edges) };
            tbb::parallel_for(starts[t - 1], starts[t], [&](const size_t k) {
                const size_t i = std::get<2>(order[k]);
                lies[i] = organic_lies_within(parts[i], outline, holds, left_out, limit);
            });
        });
        ExPolygons               left;
        std::vector<BoundingBox> boxes;
        for (size_t i = 0; i < parts.size(); ++ i) {
            if (lies[i] != Lies::Near)
                boxes.emplace_back(near[i]);
            if (lies[i] == Lies::Neither)
                left.emplace_back(std::move(parts[i]));
        }
        parts = std::move(left);
        near  = std::move(boxes);
    };
    const double slack = 2. * ClipperOffsetShortestEdgeFactor;
    near = find_near();
    // The outlines of the polygons as they come lie in what holds the parts as well, so a part within cover of them is
    // held too. On most layers that leaves no part, and uniting the polygons, the loops of thousands of trees, took
    // most of the time of this check. Each is taken as offset() takes it, see below, and left out where it would drop
    // it or turn it over.
    const Polygons        around = holding.around(near);
    std::vector<Polygons> taken_of(around.size());
    tbb::parallel_for(size_t(0), around.size(), [&](const size_t k) {
        if (Polygons taken = offset_input(Polygons{ around[k] }, cover);
            taken.size() == 1 && turning(taken.front()) == turning(around[k]))
            taken_of[k] = std::move(taken);
    });
    Polygons                 own;
    std::vector<BoundingBox> left_out;
    for (size_t k = 0; k < around.size(); ++ k)
        if (taken_of[k].empty())
            left_out.emplace_back(get_extents(around[k]));
        else
            own.emplace_back(std::move(taken_of[k].front()));
    leave_out_held(std::move(own), left_out, double(cover) * (1. - slack) - 10.);
    if (parts.empty())
        return {};
    NearPolygons holding_near;
    holding_near.append(union_(holding.around(near)));
    near = find_near();
    // The outline of what offset() grows: the polygons as it takes them, see offset_input(), which drops a point closer
    // than ClipperOffsetShortestEdgeFactor times cover to the last one kept, moving the outline by as much, so that a
    // hole close to its contour may cross it. Where it drops the contour of a sliver and keeps its hole, or turns a
    // sliver over, they are united as offset() grows them, where such a hole or a polygon turned over adds nothing.
    Polygons taken    = offset_input(holding_near.polygons, cover);
    bool     as_it_is = taken.size() == holding_near.polygons.size();
    for (size_t k = 0; as_it_is && k < taken.size(); ++ k)
        as_it_is = turning(taken[k]) == turning(holding_near.polygons[k]);
    if (! as_it_is)
        taken = union_(taken, pftPositive);
    leave_out_held(std::move(taken), {}, double(cover) * (as_it_is ? 1. - slack : 1.) - 10.);
    if (parts.empty())
        return {};
    near = find_near();
    std::vector<Polygons> hanging(parts.size());
    tbb::parallel_for(size_t(0), parts.size(), [&](const size_t i) {
        hanging[i] = diff(to_polygons(parts[i]),
            offset(organic_footing_near_box(holding_near, near[i], cover, jtMiter), cover));
    });
    return { std::move(parts), std::move(hanging) };
}

void organic_grow_trees_inside_hollow_bodies(SupportGeneratorLayersPtr &bodies, const std::vector<Polygons> &roofs,
    const std::vector<Polygons> &model_whole, const TreeSupportSettings &config, const coord_t reach,
    const coord_t first_layer_width, const std::vector<double> &roof_angles,
    const std::function<void()> &throw_on_cancel, const std::vector<Polygons> &base_roofs,
    const std::vector<double> &base_angles, const std::vector<Polygons> &model_near, const coord_t roof_loop_clip,
    const coord_t roof_line_width, const std::vector<Polygons> &support_blockers, const Polygons &first_layer_gap)
{
    assert(bodies.size() == roofs.size() && bodies.size() == model_whole.size());
    assert(model_near.empty() || model_near.size() == model_whole.size());
    assert(base_roofs.empty() || base_roofs.size() == roofs.size());
    const coord_t width      = config.support_line_width;
    const float   half       = 0.5f * float(width);
    const double  move       = double(std::min(config.maximum_move_distance, width / 2));
    const double  merge_move = std::min(move, double(config.maximum_move_distance_slow));
    // A tip at least two lines across whatever the tip diameter: one not much wider than a line prints no loop and grows no
    // tree, see prints_loop.
    const double  tip_radius = std::min(std::max(double(config.min_radius), double(width)), double(width + reach));
    const double  pitch      = std::sqrt(3.) * (tip_radius + double(reach));
    const double  tolerance  = scaled<double>(0.005);
    // How the fill lays the loops of a roof, and the lines of one as far in from its outline.
    const RoofLoopFill roof_fill = organic_roof_loop_fill(width, roof_line_width, double(config.layer_height),
        roof_loop_clip);
    // A tree is printed as a loop half a line inside it, and a loop shorter than a line once its seam is clipped by 0.15
    // of a line is a dot, which is left out, see organic_inward_loops(): a part of a tree that would print one
    // holds nothing up.
    const auto prints_loop = [](const ExPolygon &part, const coord_t line) {
        const Polygons loops = offset(part, - 0.5f * float(line));
        return std::any_of(loops.begin(), loops.end(), [line](const Polygon &loop) { return loop.length() >= 1.15 * double(line); });
    };
    // The loops a part of a tree prints along its outline: more than one where trees merge, grown together by a neck
    // narrower than a line. A dot beside a loop is left out, see prints_loop. What is below holds up the last loop of
    // a tree where it reaches under the middle of its bead. Under the edge only, it leaves a dot hanging, printed over
    // nothing but a hair.
    struct TreeLoop
    {
        // What of the part it prints, and the inside of the middle of its bead.
        Polygons shape;
        Polygons middle;
    };
    const auto tree_loops = [half, width](const ExPolygon &part) {
        const Polygons        shape   = to_polygons(part);
        const ExPolygons      middles = offset_ex(part, - half);
        std::vector<TreeLoop> out;
        if (middles.size() > 1)
            for (const ExPolygon &middle : middles)
                if (middle.contour.length() >= 1.15 * double(width))
                    out.push_back({ intersection(offset(middle, half), shape), to_polygons(middle) });
        if (out.empty())
            out.push_back({ shape, to_polygons(middles) });
        return out;
    };
    // The lowest layer of the layers each one stands on, which a tree going straight down reaches.
    std::vector<size_t> floor(bodies.size(), 0);
    for (size_t i = 1; i < bodies.size(); ++ i)
        floor[i] = bodies[i] != nullptr && bodies[i - 1] != nullptr && std::abs(bodies[i]->bottom_z - bodies[i - 1]->print_z) < EPSILON ?
            floor[i - 1] : i;
    struct Tree
    {
        Vec2d    center;
        double   radius;
        bool     lean;
        Vec2d    direction;
        // What it prints on the layer above, or on this one once placed.
        Polygons shape;
        // How far the model inside a body reaches into its disc.
        double   cut;
    };
    // What each layer prints, the walls of its bodies, their solid parts and its roofs: the
    // material the trees stand on and keep out of, and carry on the layer below; and the inside of its bodies, where the
    // trees grow, their walls fusing with the wall of the body by a quarter of a line, as in a corner a part of a tree
    // narrower than a line, which prints nothing, leaves it a few hundredths off the wall. The wall is printed half a
    // line inside the outline round the parts of a body at least two lines wide, and the rest as a bead along its
    // middle, but not where it is narrower than half a line, nor a dot. See organic_body_middles(). A body narrower
    // than a line all over is left out here, though the paths print a bead along its middle where it is at least half
    // a line wide: no tree stands on that bead, and none on the layer below carries it.
    struct Printed
    {
        ExPolygons islands;
        // The walls and the solid parts, and with the roofs the material.
        Polygons   walls;
        Polygons   solid;
        Polygons   material;
        Polygons   inside;
        // The solid parts of the islands with slivers, of which the paths print some, see organic_printed_slivers().
        Polygons   sliver_parts;
        // The roofs over the layer and the walls of the layer above, over the inside of the bodies, and whether the
        // material holds all of those walls, as on most layers.
        Polygons   roof_load, wall_load;
        bool       wall_held = true;
        // Where a bead of a tree stands on the material, half on it at least.
        NearPolygons stands;
        // On a layer with roofs, the walls and the solid parts but what the roofs cover and the stubs they leave, see
        // walls_near.
        Polygons   beside_roofs;
    };
    std::vector<Printed>     printed(bodies.size());
    // Polygons cut at a box, looking only at those near it: a layer holds many trees, and many outlines.
    const auto near_cut = [](const NearPolygons &polygons, const BoundingBox &box) {
        return ClipperUtils::clip_clipper_polygons_with_subject_bbox(polygons.around({ box }), box);
    };
    // What the trees keep out of: where a body lies, the model with the least XY distance, which the body kept from it,
    // and out of it, as in a hole of it, with the whole distance. Kept off by the whole distance inside a body reaching
    // into it, a tree going down would be cut there though nothing is in its way, and end over nothing. On the first
    // layer the gap of that layer as well.
    std::vector<NearPolygons> model(model_whole.size());
    std::vector<BoundingBox>  model_extents(model.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, bodies.size()), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t l = range.begin(); l < range.end(); ++ l) {
            if (throw_on_cancel)
                throw_on_cancel();
            Polygons out_of = model_near.empty() || bodies[l] == nullptr ? model_whole[l] :
                union_(diff(model_whole[l], bodies[l]->polygons), model_near[l]);
            if (l == 0 && ! first_layer_gap.empty())
                out_of = union_(out_of, first_layer_gap);
            model_extents[l] = get_extents(out_of);
            model[l].append(std::move(out_of));
            if (const SupportGeneratorLayer *layer = bodies[l]; layer != nullptr) {
                Printed   &out   = printed[l];
                const bool first = layer->bottom_z < EPSILON;
                // What each island gives, found side by side: a layer may hold hundreds of them.
                struct OfIsland {
                    bool     prints = false;
                    Polygons inside, walls, solid, sliver_parts;
                    // What of the solid parts they take for no material. The paths print a piece lying all in it only
                    // where a tree reaches it, but not over the tree, see organic_split_solid_islands().
                    Polygons slivers;
                    // What the first wall leaves of the narrow parts of a base interface, a line wide at least: a
                    // thinner strip would print as crumbs, and the trees grow under what lies over it instead.
                    Polygons narrow_rest;
                };
                ExPolygons            islands = union_ex(layer->polygons);
                std::vector<OfIsland> of_islands(islands.size());
                NearPolygons          solid_near;
                solid_near.append(layer->solid_polygons);
                tbb::parallel_for(size_t(0), islands.size(), [&](const size_t i) {
                    const ExPolygon &island = islands[i];
                    OfIsland        &found  = of_islands[i];
                    found.prints = ! offset(island, - half).empty();
                    if (found.prints) {
                        if (first) {
                            // Loads can start on the very next layer, without a tree coming down from above. The
                            // interior beyond the flange perimeter and its holes need feet under such loads too.
                            Polygons inside = offset(island, - float(first_layer_width));
                            for (Polygon hole : island.holes) {
                                hole.reverse();
                                inside.push_back(std::move(hole));
                            }
                            found.inside = union_(inside);
                        }
                        bool     walled = ! first;
                        // A sliver of a solid part narrower than a line holds nothing up: the trees grow under what
                        // lies over it, and under what the paths print of it. See organic_solid_material().
                        Polygons solid  = first ? Polygons() :
                            organic_solid_material(island, solid_near.around({ get_extents(island.contour).inflated(
                                SCALED_EPSILON) }), width, walled, &found.slivers, &found.sliver_parts);
                        if (walled) {
                            // A body wide enough for one gets a second wall too, but the paths decide on it by the outline
                            // they print, whose area may fall on the other side of the threshold: the trees grow up to the
                            // first wall, and the paths cut them against the second one where they print it. See
                            // generate_support_toolpaths().
                            Polygons in = offset(island, - 0.75f * float(width));
                            // What the paths print of the island: the walls round its parts at least two lines wide,
                            // or round the whole of it where it is narrower all over, and the beads along the middle
                            // of the rest, which leave out a part too short for one, a dot, even one wider than a line.
                            const Polygons outline = to_polygons(island);
                            ExPolygons     looped  = closing_ex(outline, float(SCALED_EPSILON),
                                float(SCALED_EPSILON) + half);
                            Polygons       walls;
                            for (const ThickPolyline &middle : organic_body_middles(outline, looped, width, 0.))
                                append(walls, organic_bead(middle));
                            append(walls, offset(looped, half));
                            found.walls = diff(intersection(walls, outline), in);
                            if (! layer->narrow_interface.empty()) {
                                Polygons printed_here = diff(walls, offset(island, - float(width)));
                                append(printed_here, solid);
                                Polygons rest = opening(diff(intersection(layer->narrow_interface, outline),
                                    printed_here), half);
                                append(solid, rest);
                                found.narrow_rest = std::move(rest);
                            }
                            // A hole in a body is as open as its inside: the trees grow in it too, beside its walls.
                            Polygons holes;
                            for (Polygon hole : island.holes) {
                                hole.reverse();
                                holes.push_back(std::move(hole));
                            }
                            found.inside = diff(union_(in, offset(holes, 0.25f * float(width))), solid);
                            found.solid  = std::move(solid);
                        } else if (! first)
                            found.solid = to_polygons(island);
                    }
                });
                Polygons slivers, narrow_rest;
                for (size_t i = 0; i < islands.size(); ++ i)
                    if (OfIsland &found = of_islands[i]; found.prints) {
                        append(out.inside, std::move(found.inside));
                        append(out.walls, std::move(found.walls));
                        append(out.solid, std::move(found.solid));
                        append(out.sliver_parts, std::move(found.sliver_parts));
                        append(slivers, std::move(found.slivers));
                        append(narrow_rest, std::move(found.narrow_rest));
                        out.islands.emplace_back(std::move(islands[i]));
                    }
                bodies[l]->solid_slivers    = std::move(slivers);
                bodies[l]->narrow_interface = std::move(narrow_rest);
                out.material = out.walls;
                append(out.material, out.solid);
                // Interface contours are planning envelopes. Sparse bottom interfaces receive local footing under
                // the actual base/tree paths in organic_anchor_interfaces() after their pattern is printed.
                append(out.material, roofs[l]);
                tbb::parallel_invoke([&] { out.stands.append(offset(out.material, half)); },
                    [&] {
                        if (roofs[l].empty())
                            return;
                        Polygons solid = layer->narrow_interface.empty() ? out.solid :
                            diff(out.solid, offset(layer->narrow_interface, float(SCALED_EPSILON)));
                        append(solid, out.walls);
                        // A stub the roofs leave of a wall does not print, shorter than 0.4 of a line.
                        out.beside_roofs = opening(diff(solid, roofs[l]), 0.2f * float(width));
                    });
            }
        }
    // Layer by layer: the layers that take long lie next to each other, and one thread would get them all.
    }, tbb::simple_partitioner());
    // The part of a hole of a body that opens to the outside going down, as where two branches merge going up around the
    // gap between them: a tree in it would go on in the body only and leave what it printed over the hole on nothing.
    // Trees keep out of it, and a tree leaning into its wall ends in the wall.
    {
        // The holes of each layer, the outlines of the bodies below them, and what of the holes lies out of those.
        struct Holes {
            Polygons holes, enclosed, open;
        };
        std::vector<Holes> holes(bodies.size());
        tbb::parallel_for(size_t(1), std::max<size_t>(bodies.size(), 1), [&](const size_t l) {
            if (floor[l] != floor[l - 1])
                return;
            Holes &here = holes[l];
            for (const ExPolygon &island : printed[l].islands)
                for (Polygon hole : island.holes) {
                    hole.reverse();
                    here.holes.push_back(std::move(hole));
                }
            if (here.holes.empty())
                return;
            for (const ExPolygon &island : printed[l - 1].islands)
                here.enclosed.push_back(island.contour);
            here.open = diff(here.holes, diff(here.enclosed, Polygons()));
        });
        // Going up, what opens into a hole open below is open as well.
        for (size_t l = 1; l < bodies.size(); ++ l)
            if (Holes &here = holes[l]; ! here.holes.empty() && ! holes[l - 1].open.empty())
                here.open = diff(here.holes, diff(here.enclosed, holes[l - 1].open));
        tbb::parallel_for(size_t(1), std::max<size_t>(bodies.size(), 1), [&](const size_t l) {
            if (const Polygons &open = holes[l].open; ! open.empty())
                printed[l].inside = diff(printed[l].inside, offset(open, 0.25f * float(width)));
        });
    }
    // The loads that do not depend on the trees are found ahead, side by side.
    tbb::parallel_for(size_t(0), bodies.size(), [&](const size_t l) {
        if (throw_on_cancel)
            throw_on_cancel();
        Printed &here = printed[l];
        if (bodies[l] == nullptr || here.islands.empty())
            return;
        if (l + 1 < roofs.size())
            here.roof_load = intersection(roofs[l + 1], here.inside);
        if (l + 1 < bodies.size() && floor[l + 1] == floor[l]) {
            here.wall_load = intersection(printed[l + 1].walls, here.inside);
            here.wall_held = organic_unheld(union_ex(here.wall_load), float(width), here.material, {}).parts.empty();
        }
    });
    // The room over the top of the model, and over the whole XY distance from it beside the body of the layer below,
    // where the layer below holds nothing up, but for where a tree may rest on the model, within the least XY distance
    // of it: a tree widens over it by half a line for each layer above the model at most, as a bead stands on what lies
    // within half a line of it, and keeps out of the rest, else it would print a part of it over nothing where the
    // model cut the tree below short. Not by the move of a layer: a tree going up along a face of the model steeper
    // than the branch angle would be kept ever farther from it. No tree rests on a support blocker, which the model
    // with the least XY distance holds too, nor over the bottom gap on a top in one.
    std::vector<Polygons> over_model(bodies.size());
    for (size_t l = 1; l < bodies.size() && (! config.support_rests_on_model || ! model_near.empty()); ++ l)
        if (bodies[l] != nullptr && floor[l] != l) {
            const BoundingBox box = get_extents(bodies[l]->polygons).inflated(coord_t(half) + SCALED_EPSILON);
            Polygons          room = over_model[l - 1];
            Polygons          top  = near_cut(model[l - 1], box);
            if (config.support_rests_on_model && ! top.empty()) {
                Polygons rest = ClipperUtils::clip_clipper_polygons_with_subject_bbox(model_near[l - 1], box);
                for (const size_t k : { l - 1 - std::min(l - 1, config.z_distance_bottom_layers), l - 1 })
                    if (k < support_blockers.size() && ! support_blockers[k].empty())
                        rest = diff(rest,
                            ClipperUtils::clip_clipper_polygons_with_subject_bbox(support_blockers[k], box));
                top = diff(top, rest);
            }
            append(room, std::move(top));
            // United first, or the seam between the room and the top of the model beside it would open;
            // kept a line round the inside of the bodies, where the trees grow, not to carry it over the model.
            if (! room.empty() && ! (room = diff(offset(union_(room), - half),
                    near_cut(model[l], box))).empty())
                over_model[l] = intersection(room, offset(printed[l].inside, float(width)));
        }
    std::vector<Tree> trees;
    for (size_t l = bodies.size(); l -- > 0;) {
        if (throw_on_cancel)
            throw_on_cancel();
        SupportGeneratorLayer *layer   = bodies[l];
        const bool             stacked = l + 1 < bodies.size() && floor[l + 1] == floor[l];
        if (layer == nullptr || ! stacked || printed[l].islands.empty())
            trees.clear();
        if (layer == nullptr || printed[l].islands.empty())
            continue;
        const Printed &here = printed[l];
        // The roofs over this layer and the beads the layer above prints, its walls, its solid parts, what of their
        // slivers it prints given its trees, grown by now, and its trees, over the inside of the bodies: the loads the
        // trees carry.
        const Polygons roof_load = std::move(printed[l].roof_load), wall_load = std::move(printed[l].wall_load);
        Polygons       solid_above, solid_load, tree_load;
        tbb::parallel_invoke(
            [&] {
                if (! stacked)
                    return;
                solid_above = organic_printed_slivers(printed[l + 1].sliver_parts, *bodies[l + 1], width);
                append(solid_above, printed[l + 1].solid);
                solid_load = intersection(solid_above, here.inside);
            },
            [&] {
                if (stacked)
                    tree_load = intersection(bodies[l + 1]->inner_trees, here.inside);
            });
        if (trees.empty() && roof_load.empty() && here.wall_held && solid_load.empty() && tree_load.empty())
            continue;
        BoundingBox where = get_extents(roof_load);
        where.merge(get_extents(wall_load));
        where.merge(get_extents(solid_load));
        where.merge(get_extents(tree_load));
        for (const Tree &tree : trees)
            where.merge(get_extents(tree.shape));
        where.offset(coord_t(2. * pitch));
        ExPolygons islands;
        for (const ExPolygon &island : here.islands)
            if (get_extents(island.contour).overlap(where))
                islands.push_back(island);
        const Polygons material = ClipperUtils::clip_clipper_polygons_with_subject_bbox(here.material, where);
        // The model and the room over its top that the trees keep out of.
        Polygons obstacle = near_cut(model[l], where);
        append(obstacle, ClipperUtils::clip_clipper_polygons_with_subject_bbox(over_model[l], where));
        obstacle = union_(obstacle);
        const Polygons blocked  = union_(obstacle, ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[l], where));
        const Polygons inside   = ClipperUtils::clip_clipper_polygons_with_subject_bbox(here.inside, where);
        // The outline of the model inside the bodies, made when needed.
        AABBTreeLines::LinesDistancer<Line> model_lines;
        BoundingBox                         model_box;
        bool                                model_made = false;
        const auto                          model_in   = [&]() -> const BoundingBox & {
            if (! model_made) {
                const Polygons in_bodies = intersection(obstacle, inside);
                model_box   = get_extents(in_bodies);
                model_lines = AABBTreeLines::LinesDistancer<Line>{ to_lines(in_bodies) };
                model_made  = true;
            }
            return model_box;
        };
        const bool first = layer->bottom_z < EPSILON;
        // The walls and the solid parts of a layer near the loads, but where a roof of the layer lies over them: the
        // roof prints there, and they do not. What fills the narrow parts of a base interface between the walls is
        // none of them, but a plate as thin as the interface, often a dot.
        const auto walls_near = [&](const size_t i) {
            // A roof leaves a wall open, and an open wall only cut at the box may turn over, see organic_in_box().
            if (! ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[i], where).empty())
                return organic_in_box({ &printed[i].beside_roofs }, where);
            Polygons solid = ClipperUtils::clip_clipper_polygons_with_subject_bbox(printed[i].solid, where);
            if (! solid.empty() && ! bodies[i]->narrow_interface.empty())
                solid = diff(solid, offset(ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                    bodies[i]->narrow_interface, where), float(SCALED_EPSILON)));
            append(solid, ClipperUtils::clip_clipper_polygons_with_subject_bbox(printed[i].walls, where));
            return solid;
        };
        // Where the trees may grow out of the bodies, made when a tree first is out of them, as on few layers.
        // A sparse first layer need not have a bead under a tree. Reserve its foot even inside the body; the first
        // layer filler prints these feet separately from the remaining flange where they could fall between its lines.
        NearPolygons   free_out;
        std::once_flag free_out_made;
        const auto     room_out = [&]() -> const NearPolygons & {
            std::call_once(free_out_made, [&]() {
                free_out.append(diff(Polygons{ where.polygon() },
                    first ? blocked : union_(to_polygons(islands), blocked)));
            });
            return free_out;
        };
        // Where they may grow in the bodies, the walls they lean to and those they fuse with, found side by side.
        NearPolygons                        free_in;
        Polygons                            near_here, near_above;
        AABBTreeLines::LinesDistancer<Line> walls;
        tbb::parallel_invoke([&] { free_in.append(diff(inside, blocked)); },
            [&] {
                if (first)
                    room_out();
            },
            [&] { walls = AABBTreeLines::LinesDistancer<Line>{ to_lines(islands) }; },
            [&] { near_here = walls_near(l); },
            [&] {
                if (stacked && ! trees.empty())
                    near_above = walls_near(l + 1);
            });
        // Those of this layer, and of the layer above, which the trees going into a wall there are fused with: a tree
        // fuses with the wall by a quarter of a line, see Printed. The latter are made when first needed where no tree
        // comes from the layer above, by the first of the trees checked in parallel to come to it.
        NearPolygons   walls_here;
        NearPolygons   walls_above;
        std::once_flag walls_above_made;
        walls_here.append(std::move(near_here));
        walls_here.grow = walls_above.grow = 0.25f * float(width);
        if (! trees.empty())
            std::call_once(walls_above_made, [&]() { walls_above.append(std::move(near_above)); });
        // Whether a loop printed on the layer above is fused with a wall there by more than a hair, as one going into
        // the wall is, not with a corner only.
        const auto fused = [&](const TreeLoop &loop) {
            std::call_once(walls_above_made, [&]() {
                if (stacked)
                    walls_above.append(walls_near(l + 1));
            });
            return walls_above.touch(offset(loop.shape, - 0.15f * float(width)));
        };
        // What a tree prints on this layer: inside the body beside its walls, or out of it where it went out of it, and
        // on the first layer, in the body or its holes, in the flange that prints its foot.
        // The first layer prints lines of its own, wider than those of the base as a rule: a tree is two of them across
        // there at least, or with no expansion of the first layer it prints neither a loop nor a fill.
        const coord_t line = first ? std::max(width, first_layer_width) : width;
        // What a tree prints in space, clipped to its disc first: a layer holds many trees, and its free area is as large as
        // the layer.
        const auto shape_in = [&](const Tree &tree, const NearPolygons &space) {
            Polygon disc = make_circle(std::max(tree.radius, double(line)), tolerance);
            disc.translate(Point(tree.center.cast<coord_t>()));
            const BoundingBox box = get_extents(disc).inflated(SCALED_EPSILON);
            ExPolygons parts = union_ex(opening(intersection(Polygons{ std::move(disc) }, near_cut(space, box)),
                0.5f * float(line), jtRound, tolerance));
            parts.erase(std::remove_if(parts.begin(), parts.end(), [&prints_loop, line](const ExPolygon &part) { return ! prints_loop(part, line); }), parts.end());
            return to_polygons(std::move(parts));
        };
        // How far the model inside a body reaches into the disc of a tree, and the way out of it.
        const auto model_depth = [&](const Tree &tree) -> std::pair<double, Vec2d> {
            const double radius = std::max(tree.radius, double(line));
            const Point  center(tree.center.cast<coord_t>());
            if (const BoundingBox &box = model_in(); box.defined && box.overlap(BoundingBox(center, center).inflated(coord_t(radius))))
                if (const auto [distance, index, nearest] = model_lines.distance_from_lines_extra<true>(center); distance < radius) {
                    const Vec2d away = distance < 0. ? Vec2d(nearest - tree.center) : Vec2d(tree.center - nearest);
                    if (const double norm = away.norm(); norm > EPSILON)
                        return { radius - distance, away / norm };
                }
            return { 0., Vec2d::Zero() };
        };
        const auto place = [&](Tree &tree) {
            const Point center(tree.center.cast<coord_t>());
            const bool  in = ! first && (tree.lean ||
                std::any_of(islands.begin(), islands.end(), [&center](const ExPolygon &island) { return island.contour.contains(center); }));
            tree.shape = shape_in(tree, in ? free_in : room_out());
            return in;
        };
        // Going down from the layer above: a tree that stands on the material of this layer ends on it; a leaning one
        // moves toward the nearest wall, and on through it once it reaches it, until it is too thin to print.
        std::vector<Tree>   next;
        std::vector<Vec2d>  shifts;
        std::vector<double> remaining;
        // The trees of a layer are checked and placed each on its own, in parallel: a large layer holds thousands.
        using Range = tbb::blocked_range<size_t>;
        std::vector<char> ended(trees.size());
        // How far a leaning one is from the nearest wall, and where that is, with whether it is free to turn to it.
        struct ToWall {
            double distance = 0.;
            Vec2d  nearest  = Vec2d::Zero();
            bool   free     = false;
        };
        std::vector<ToWall> to_walls(trees.size());
        tbb::parallel_for(Range(0, trees.size()), [&](const Range &range) {
            for (size_t i = range.begin(); i < range.end(); ++ i) {
                const Tree &tree = trees[i];
                ended[i] = diff(tree.shape,
                    near_cut(here.stands, get_extents(tree.shape).inflated(SCALED_EPSILON))).empty();
                if (ended[i] || ! tree.lean)
                    continue;
                const Point center(tree.center.cast<coord_t>());
                const auto [distance, line, nearest] = walls.distance_from_lines_extra<false>(center);
                to_walls[i] = { distance, nearest, distance > move && contains(free_in.polygons, center) };
            }
        });
        for (size_t i = 0; i < trees.size(); ++ i) {
            if (ended[i])
                continue;
            Tree &tree = trees[i];
            // The layers it goes on for, to the bottom, or to the wall.
            double layers = double(l - floor[l]);
            Vec2d  shift  = Vec2d::Zero();
            if (tree.lean) {
                const auto &[distance, nearest, free] = to_walls[i];
                if (free)
                    tree.direction = (nearest - tree.center) / distance;
                shift  = move * tree.direction;
                layers = std::min(layers, distance / move);
            }
            // No wider than the trunk diameter allows, but never narrower than the tip the tree started from, which a
            // trunk diameter below it would leave unprintable: two nozzles allow a trunk narrower than a base line.
            tree.radius = std::min(tree.radius + config.branch_radius_increase_per_layer, std::max(double(config.max_radius), tip_radius));
            next.push_back(std::move(tree));
            shifts.push_back(shift);
            remaining.push_back(layers);
        }
        // The trees pair up, the nearest first, each with a tree going the same way that it touches before either ends,
        // and is printed with as one; the two move toward each other by the preferred angle, a leaning one by the branch
        // angle at most in all, and become one where they meet. Each moving toward its nearest one instead, the trees
        // of a lattice pull apart as much as together.
        using Pairs = std::vector<std::tuple<double, size_t, size_t>>;
        std::vector<Pairs> pairs_of(next.size());
        tbb::parallel_for(size_t(0), next.size(), [&](const size_t i) {
            for (size_t j = i + 1; j < next.size(); ++ j)
                if (const double distance = (next[j].center - next[i].center).norm(); next[i].lean == next[j].lean &&
                    distance - next[i].radius - next[j].radius <=
                        2. * merge_move * std::min(remaining[i], remaining[j]))
                    pairs_of[i].emplace_back(distance, i, j);
        });
        Pairs pairs;
        for (Pairs &found : pairs_of)
            append(pairs, std::move(found));
        std::sort(pairs.begin(), pairs.end());
        std::vector<bool> paired(next.size(), false);
        for (const auto &[distance, i, j] : pairs)
            if (! paired[i] && ! paired[j]) {
                paired[i] = paired[j] = true;
                if (distance <= 2. * merge_move) {
                    next[i].center = 0.5 * (next[i].center + next[j].center);
                    next[i].radius = std::max(next[i].radius, next[j].radius);
                    shifts[i]      = 0.5 * (shifts[i] + shifts[j]);
                    next[i].cut    = std::max(next[i].cut, next[j].cut);
                    next[j].radius = 0.;
                    // The one it became goes on from what both printed on the layer above.
                    append(next[i].shape, std::move(next[j].shape));
                } else {
                    const Vec2d toward = (next[j].center - next[i].center) * (merge_move / distance);
                    shifts[i] += toward;
                    shifts[j] -= toward;
                }
            }
        // Where each tree stands before its move, see place_next.
        std::vector<Vec2d> unmoved(next.size());
        for (size_t i = 0; i < next.size(); ++ i) {
            unmoved[i] = next[i].center;
            if (const double norm = shifts[i].norm(); norm > move)
                next[i].center += shifts[i] * (move / norm);
            else
                next[i].center += shifts[i];
        }
        trees.clear();
        Polygons grown_in;
        Polygons grown_out;
        std::vector<char> placed_in(next.size());
        // What the trees that went into a wall printed beside it on the layer above, by tree.
        std::vector<Polygons> in_wall(next.size());
        // Made when first needed, which the trees placed in parallel must not do.
        if (! next.empty())
            model_in();
        // The model inside a body takes a part of the disc of a tree that runs into it, or that it widens under going
        // down: the tree moves away from it as far as it went into it farther than on the layer above, rather than
        // shrinking until it ends beside it, its last bead over nothing, with a tree under it that the model would cut
        // in turn, and so on down, a stack of short tubes along the model. It keeps out of its disc what the model took
        // where it started, which lies under what it holds up, and what a step of the model took, farther in than half
        // a line, which no move of a layer gets it out of.
        const auto keep_off_model = [&](Tree &tree) {
            if (const auto [depth, away] = model_depth(tree);
                depth > tree.cut && depth - tree.cut <= 0.5 * double(line))
                tree.center += (depth - tree.cut) * away;
            else
                tree.cut = depth;
        };
        const auto place_next = [&](const size_t i) {
            if (Tree &tree = next[i]; tree.radius > 0.) {
                // The cut it carries from the layer above, for where it stood, see below.
                const double cut = tree.cut;
                keep_off_model(tree);
                // A tree goes on from what it printed on the layer above: a part of its disc beyond the model or a roof is
                // no part of it, but the start of a tube holding nothing up.
                const Polygons above = std::move(tree.shape);
                const auto     place_under = [&]() {
                    const bool in = place(tree);
                    ExPolygons parts = union_ex(tree.shape);
                    parts.erase(std::remove_if(parts.begin(), parts.end(), [&above](const ExPolygon &part) {
                        return intersection(to_polygons(part), ClipperUtils::clip_clipper_polygons_with_subject_bbox(above,
                            get_extents(part.contour).inflated(SCALED_EPSILON))).empty(); }), parts.end());
                    tree.shape = to_polygons(std::move(parts));
                    return in;
                };
                placed_in[i] = place_under();
                // A leaning tree that goes into a wall ends in it once what is left of it beside the wall prints
                // nothing after its move, though it would print where it stood. What it printed on the layer above lies
                // beside the wall, and the wall holds it, as a solid part of the body would, if it is fused with the
                // wall of that layer, or the wall here reaches under the middle of its bead. It lies no deeper than the
                // thinnest part of a tree that prints, a little more than a line, and the move of a layer; up to half a
                // line deeper where the model moved the tree away from it, see above, and up to the move of a layer
                // deeper again where it merged with another tree on this layer, going on from what that one printed as
                // well. Farther from the wall than a line and the move of a layer, a sliver of it would get a tree
                // under it otherwise, which would go into the wall in turn and end short of it the same way, and so on
                // down: a stack of short tubes along the wall.
                if (tree.lean && tree.shape.empty()) {
                    Tree stood   = tree;
                    stood.center = unmoved[i];
                    place(stood);
                    if (! stood.shape.empty()) {
                        for (const ExPolygon &part : union_ex(above))
                            for (TreeLoop &loop : tree_loops(part))
                                if (walls_here.touch(fused(loop) ? loop.shape : loop.middle))
                                    append(in_wall[i], std::move(loop.shape));
                        // Short of a wall, where a roof, what fills a narrow part of a base interface or the model bars
                        // its way to it, it goes on where it stood, kept off the model there as a tree that does not
                        // lean is, or just where it stood if that prints nothing. It would end beside what bars its
                        // way, the last thing it printed touching nothing below, as a roof prints its lines inside its
                        // outline, and a tree growing under that would lean into it in turn and end the same way, and
                        // so on down: a stack of short tubes along it.
                        if (in_wall[i].empty()) {
                            tree.center  = unmoved[i];
                            tree.cut     = cut;
                            keep_off_model(tree);
                            placed_in[i] = place_under();
                            if (tree.shape.empty() && tree.center != unmoved[i]) {
                                tree.center  = unmoved[i];
                                placed_in[i] = place_under();
                            }
                        }
                    }
                }
            }
        };
        tbb::parallel_for(Range(0, next.size()), [&](const Range &range) {
            for (size_t i = range.begin(); i < range.end(); ++ i)
                place_next(i);
        });
        Polygons into_walls;
        for (size_t i = 0; i < next.size(); ++ i) {
            if (Tree &tree = next[i]; tree.radius > 0. && ! tree.shape.empty()) {
                append(placed_in[i] ? grown_in : grown_out, tree.shape);
                trees.push_back(std::move(tree));
            }
            append(into_walls, std::move(in_wall[i]));
        }
        // A tip placed at center, its shape empty where it prints nothing. Over a spike or a blade of the model below,
        // which the tree going down would go into, it would be cut round it there and go on as parts of a tube on its
        // sides, each under a part of the tree, a stack of tubes: it starts beside it instead, moved off it by as much
        // as the tree would go into it farther than its moves of the layers down to it get it out of, up to its radius
        // and reach, within which it still holds what it was placed under.
        const double widest = std::max(double(config.max_radius), tip_radius);
        const auto   beside = [&](const Vec2d &center) -> Vec2d {
            const Point at(center.cast<coord_t>());
            for (size_t k = l; k -- > floor[l];) {
                const double radius = std::max(std::min(tip_radius + config.branch_radius_increase_per_layer *
                    double(l - k), widest), double(line));
                const coord_t     r = coord_t(radius) + SCALED_EPSILON;
                const BoundingBox box(at - Point(r, r), at + Point(r, r));
                if (! model_extents[k].overlap(box))
                    continue;
                Polygon disc = make_circle(radius, tolerance);
                disc.translate(at);
                const Polygons near = near_cut(model[k], get_extents(disc).inflated(SCALED_EPSILON));
                if (intersection(Polygons{ std::move(disc) }, near).empty())
                    continue;
                const AABBTreeLines::LinesDistancer<Line> outline{ to_lines(near) };
                const auto [distance, index, nearest] = outline.distance_from_lines_extra<true>(at);
                const Vec2d  away = distance < 0. ? Vec2d(nearest - center) : Vec2d(center - nearest);
                const double norm = away.norm();
                const double need = radius - distance - move * double(l - k);
                if (norm <= EPSILON || need <= 0. || need > tip_radius + double(reach))
                    return center;
                return center + away * (need / norm);
            }
            return center;
        };
        const auto tip_at = [&](const Vec2d &center) {
            const auto [distance, line, nearest] = walls.distance_from_lines_extra<false>(Point(center.cast<coord_t>()));
            Tree tip{ center, tip_radius, true, distance > 0. ? Vec2d((nearest - center) / distance) : Vec2d(1., 0.), {}, 0. };
            tip.cut = model_depth(tip).first;
            // It leans until what is left of it inside the wall is too thin to print, unless it reaches the bottom first, or
            // would stand on the model going straight down.
            if (distance + tip_radius - 1.75 * double(width) > move * double(l - floor[l])) {
                tip.lean = false;
                Polygon disc = make_circle(tip_radius, tolerance);
                disc.translate(Point(center.cast<coord_t>()));
                const BoundingBox box = get_extents(disc);
                for (size_t k = floor[l]; k < l && ! tip.lean; ++ k)
                    tip.lean = model_extents[k].overlap(box) &&
                        ! intersection(Polygons{ disc }, near_cut(model[k], box)).empty();
            }
            place(tip);
            return tip;
        };
        // The outline of what the trees keep out of beside the walls, made when needed.
        AABBTreeLines::LinesDistancer<Line> blocked_lines;
        std::once_flag                      blocked_lines_made;
        // The distance from it at which a loop round the middle of a tip prints beside it, see prints_loop.
        const double clear = (0.5 + 1.2 / (2. * M_PI)) * double(line);
        // Moved off the model where it would print nothing, as against a wall, it is placed where it was. Where it
        // prints nothing there, as a roof beside it leaves too little of it, or as it lies over the tip of a corner of
        // a roof, which holds nothing up, within half a line of its outline, it is moved off that so far that a loop
        // round its middle prints: it reaches back up to it, and so still lies under what it was placed for.
        const auto new_tip = [&](const Vec2d &placed) {
            const Vec2d center = beside(placed);
            Tree        tip    = tip_at(center);
            if (tip.shape.empty() && center != placed)
                tip = tip_at(placed);
            if (tip.shape.empty() && (! blocked.empty() || ! layer->narrow_interface.empty())) {
                std::call_once(blocked_lines_made, [&]() {
                    blocked_lines = AABBTreeLines::LinesDistancer<Line>{ to_lines(union_(blocked,
                        ClipperUtils::clip_clipper_polygons_with_subject_bbox(layer->narrow_interface, where))) };
                });
                if (blocked_lines.get_lines().empty())
                    return tip;
                const auto [distance, index, nearest] =
                    blocked_lines.distance_from_lines_extra<true>(Point(placed.cast<coord_t>()));
                if (distance > - double(half) && distance < clear) {
                    // Right on the outline, as over the tip of a corner, square off a side of it.
                    const Vec2d away = std::abs(distance) > double(SCALED_EPSILON) ?
                        Vec2d((placed - nearest) / distance) :
                        Vec2d(blocked_lines.get_line(index).normal().cast<double>().normalized());
                    if (Tree moved = tip_at(placed + (clear - distance) * away); ! moved.shape.empty())
                        return moved;
                }
            }
            return tip;
        };
        // Tips under the parts of a load farther than cover from what holds it: on every point of a hexagonal lattice
        // fixed in the object's coordinates inside a part, and one more where a point of it is still farther from them.
        const auto grow_tips = [&](const Polygons &hanging, const float cover) {
            const double     tip_pitch = std::sqrt(3.) * (tip_radius + double(cover));
            const ExPolygons parts     = union_ex(hanging);
            if (parts.empty())
                return;
            // Made when first needed, which the tips placed in parallel must not do.
            model_in();
            std::vector<std::vector<Tree>> tips_of(parts.size());
            tbb::parallel_for(size_t(0), parts.size(), [&](const size_t k) {
                const ExPolygon   &part = parts[k];
                std::vector<Tree> &tips = tips_of[k];
                // Placed side by side, and taken in their order, but where one taken before stands close.
                const auto add_tips = [&](const std::vector<Vec2d> &centers) {
                    const auto close = [&tips, tip_radius](const Vec2d &center) {
                        return std::any_of(tips.begin(), tips.end(), [&center, tip_radius](const Tree &tip) {
                            return (tip.center - center).norm() < 0.5 * tip_radius; });
                    };
                    std::vector<Tree> placed(centers.size());
                    tbb::parallel_for(size_t(0), centers.size(), [&](const size_t i) {
                        if (! close(centers[i]))
                            placed[i] = new_tip(centers[i]);
                    });
                    for (size_t i = 0; i < centers.size(); ++ i)
                        if (! placed[i].shape.empty() && ! close(centers[i]))
                            tips.push_back(std::move(placed[i]));
                };
                std::vector<Vec2d> centers;
                const double      row = 0.5 * std::sqrt(3.) * tip_pitch;
                const BoundingBox box = get_extents(part.contour);
                for (auto j = std::floor(double(box.min.y()) / row); j * row <= double(box.max.y()); ++ j)
                    for (auto i = std::floor(double(box.min.x()) / tip_pitch) - 1.; i * tip_pitch <= double(box.max.x()); ++ i)
                        if (const Vec2d center(i * tip_pitch + (int64_t(j) % 2 == 0 ? 0. : 0.5 * tip_pitch), j * row);
                            part.contains(Point(center.cast<coord_t>())))
                            centers.push_back(center);
                add_tips(centers);
                for (int round = 0; round < 4; ++ round) {
                    Polygons covered;
                    for (const Tree &tip : tips)
                        append(covered, tip.shape);
                    ExPolygons rest = diff_ex(to_polygons(part), offset(covered, cover));
                    rest.erase(std::remove_if(rest.begin(), rest.end(), [tolerance](const ExPolygon &piece) { return offset(piece, - float(tolerance)).empty(); }), rest.end());
                    if (rest.empty())
                        break;
                    centers.clear();
                    for (const ExPolygon &piece : rest) {
                        Point center = piece.contour.centroid();
                        if (! piece.contains(center))
                            center = *std::min_element(piece.contour.points.begin(), piece.contour.points.end(),
                                [&center](const Point &a, const Point &b) { return (a - center).cast<double>().squaredNorm() < (b - center).cast<double>().squaredNorm(); });
                        centers.push_back(center.cast<double>());
                    }
                    add_tips(centers);
                }
            });
            for (std::vector<Tree> &tips : tips_of)
                for (Tree &tip : tips) {
                    append(grown_in, tip.shape);
                    trees.push_back(std::move(tip));
                }
        };
        // A roof line bridges between the lines of the base within reach of them; a bead of a wall touches what is below it
        // at least, as the first layer of a second wall lies beside the first, a line from it; the spiral of a solid part
        // lays its beads anywhere over it, and a bead touches what is below where its axis lies within half its width of
        // it, see bead_reach() in OrganicToolpaths.cpp, so half a line holds a solid part; and a bead of a tree touches
        // what is below too, as a tree going into a wall ends in a bead beside it, which the wall holds, see
        // place_next.
        if (! roof_load.empty() || ! wall_load.empty() || ! solid_load.empty() || ! tree_load.empty()) {
            Polygons held = material;
            append(held, grown_out);
            // A roof line bridges between what it passes over, not between what lies within reach of it: a line between
            // two rows of tips passes over none of them. Along lines in the directions of the lowest roof layer a
            // quarter of a line apart, or along its loops where it prints loops, the stretches of the load farther from
            // what holds it than half a line less half that pitch, which a bead of a line between two of them touches,
            // get tips until none is longer than the span between two lines of the base less that much on both sides,
            // so that a point midway still lies within reach, or than half a line where it ends in the air, and no
            // stretch of a loop bends away from the line between its ends by more than a line, as such a stretch is
            // longer than two lines: in their middle, or a tip radius in from the end in the air. A tip placed in a
            // round in the way of another stretch splits it, and the next round sees what is left of it.
            const auto hold_roof_lines = [&](const Polygons &load) {
                const double      pitch  = 0.25 * double(width);
                const double      touch  = 0.5 * (double(width) - pitch);
                const double      bridge = 2. * (double(reach) - touch);
                const double      end    = std::min(0.5 * double(width), double(reach) - touch);
                const BoundingBox near   = get_extents(load).inflated(coord_t(DefaultMiterLimit * touch) + SCALED_EPSILON);
                // The part of the load a base interface prints, in lines, and the rest of it.
                const Polygons *base  = ! base_angles.empty() && ! base_roofs.empty() && ! base_roofs[l + 1].empty() ?
                    &base_roofs[l + 1] : nullptr;
                const Polygons  lined = base != nullptr ? intersection(load, *base) : Polygons();
                const Polygons  other = base != nullptr ? diff(load, *base) : load;
                // A roof printed in loops lays them along the outline of all of it but what a base interface prints,
                // not of the load, see organic_roof_loops(), and the fill those of its parts too narrow for one, see
                // organic_roof_narrow_loops(): those that come near the load, found once a
                // round finds some of the load away from what holds it. They are clipped by what holds them, see
                // diff_loops_pl(), before they are clipped to the load, which would part a loop where it starts.
                std::optional<Polygons> loops;
                // The fill keeps the lines of a roof, and of a base interface under it, half its spacing in from the
                // outline of the roof, see organic_roof_spacing(), and a line lies within half the pitch of one of
                // those taken: a stretch no farther in than half the spacing less half the pitch lies where no line
                // does, and is left out. Such stretches run along a band of a roof reaching a little past what holds
                // it, as the roofs under a shallow face of the model widen a little a layer: a tip grown for one would
                // hold no more than the outer half of the bead along the edge, a tube going down under next to nothing.
                // The roof taken in, near the load, is found once a round finds a line hanging. The roofs of a layer
                // are those of its contacts and interfaces, which may meet or overlap, and the fill takes in all of
                // them as one.
                std::optional<Polygons> lines_in;
                const auto              reaching_in = [&](std::vector<RoofStretch> found) {
                    if (! found.empty() && ! lines_in) {
                        const double kept = 0.5 * (roof_fill.spacing - pitch);
                        lines_in = offset(union_(ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[l + 1],
                            near.inflated(coord_t(2. * kept) + SCALED_EPSILON))), - float(kept));
                    }
                    found.erase(std::remove_if(found.begin(), found.end(), [&lines_in](const RoofStretch &stretch) {
                        return intersection_pl(Polylines{ stretch.along },
                            ClipperUtils::clip_clipper_polygons_with_subject_bbox(*lines_in,
                                get_extents(stretch.along).inflated(SCALED_EPSILON))).empty();
                    }), found.end());
                    return found;
                };
                for (int round = 0; round < 16; ++ round) {
                    Polygons holding = ClipperUtils::clip_clipper_polygons_with_subject_bbox(held, near);
                    append(holding, ClipperUtils::clip_clipper_polygons_with_subject_bbox(grown_in, near));
                    const Polygons           touched = offset(union_(holding), float(touch));
                    std::vector<Tree>        placed;
                    std::vector<RoofStretch> stretches;
                    if (! roof_angles.empty())
                        stretches = reaching_in(organic_hanging_roof_stretches(other, touched, roof_angles, pitch,
                            bridge, end, tip_radius));
                    else if (! other.empty() && ! diff(other, touched).empty()) {
                        if (! loops) {
                            Polygons outline = base != nullptr ? diff(roofs[l + 1], *base) : roofs[l + 1];
                            // An island the fill prints nothing of gets no loops, see organic_roof_islands().
                            outline = organic_roof_islands(outline, roof_fill).printed;
                            Polygons all = organic_roof_loops(outline, pitch);
                            append(all, organic_roof_narrow_loops(outline, organic_roof_narrow(outline, width),
                                roof_fill));
                            loops.emplace();
                            for (Polygon &loop : all)
                                if (get_extents(loop).overlap(near))
                                    loops->push_back(std::move(loop));
                        }
                        stretches = organic_hanging_roof_loop_stretches(
                            intersection_pl(diff_loops_pl(*loops, touched), other), touched, bridge, end, tip_radius,
                            double(width));
                    }
                    if (! lined.empty())
                        append(stretches, reaching_in(organic_hanging_roof_stretches(lined, touched, base_angles,
                            pitch, bridge, end, tip_radius)));
                    for (const RoofStretch &stretch : stretches) {
                        const double      apart = tip_radius + touch;
                        const BoundingBox box   = get_extents(stretch.along).inflated(coord_t(apart) + 1);
                        if (std::any_of(placed.begin(), placed.end(), [&stretch, &box, apart](const Tree &tip) {
                                const Point center(tip.center.cast<coord_t>());
                                return box.contains(center) && distance_to(stretch.along, center) < apart; }))
                            continue;
                        if (Tree tip = new_tip(stretch.at); ! tip.shape.empty())
                            placed.push_back(std::move(tip));
                    }
                    if (placed.empty())
                        break;
                    for (Tree &tip : placed) {
                        append(grown_in, tip.shape);
                        trees.push_back(std::move(tip));
                    }
                }
            };
            // What hangs of each load, see organic_unheld(). On most layers no tip grows, so it is found for all of
            // them at once, and again only of the parts a tip grown for a load before it may hold some of.
            const Polygons     grown_before = grown_in;
            const float        tree_cover   = float(double(width) + move);
            HangingParts       roof_hangs, wall_hangs, solid_hangs, tree_hangs;
            // Beside them, the trees of the layer above and what of the roofs holds them, see below.
            ExPolygons   trees_above;
            NearPolygons roofs_held;
            tbb::parallel_invoke(
                [&] {
                    if (! roof_load.empty())
                        hold_roof_lines(roof_load);
                },
                [&] { roof_hangs = organic_unheld(union_ex(roof_load), float(reach), held, grown_before); },
                [&] {
                    if (! here.wall_held)
                        wall_hangs = organic_unheld(union_ex(wall_load), float(width), held, grown_before);
                },
                [&] { solid_hangs = organic_unheld(union_ex(solid_load), half, held, grown_before); },
                [&] { tree_hangs = organic_unheld(union_ex(tree_load), tree_cover, held, grown_before); },
                [&] {
                    if (! tree_load.empty())
                        trees_above = union_ex(ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                            bodies[l + 1]->inner_trees, where));
                },
                [&] {
                    // The paths of a roof, and of what fills the narrow parts of a base interface, run half a line
                    // inside its outline: they leave the tip of a sharp corner bare, and a part narrower than a line.
                    if (tree_load.empty())
                        return;
                    Polygons roofs_here = ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[l], where);
                    append(roofs_here,
                        ClipperUtils::clip_clipper_polygons_with_subject_bbox(layer->narrow_interface, where));
                    if (! roofs_here.empty())
                        roofs_held.append(offset(offset(union_(roofs_here), float(tolerance) - half, jtRound,
                            tolerance), half - 2.f * float(tolerance), jtRound, tolerance));
                });
            const auto still_hangs = [&](HangingParts &found, const float cover) {
                if (! found.parts.empty() && grown_in.size() > grown_before.size()) {
                    // A tip covering a corner of what holds a part takes the miter there, so one held may hang too.
                    NearPolygons tips;
                    tips.append(Polygons(grown_in.begin() + grown_before.size(), grown_in.end()));
                    tips.grow = float(DefaultMiterLimit * cover);
                    std::vector<char> near_tips(found.parts.size());
                    tbb::parallel_for(size_t(0), near_tips.size(), [&](const size_t i) {
                        near_tips[i] = tips.touch(to_polygons(found.parts[i]));
                    });
                    ExPolygons again;
                    for (size_t i = 0; i < found.parts.size(); ++ i)
                        if (near_tips[i]) {
                            again.emplace_back(std::move(found.parts[i]));
                            found.hanging[i].clear();
                        }
                    append(found.hanging, organic_unheld(std::move(again), cover, held, grown_in).hanging);
                }
                Polygons hanging;
                for (Polygons &part : found.hanging)
                    append(hanging, std::move(part));
                return hanging;
            };
            if (! roof_load.empty()) {
                Polygons hanging = still_hangs(roof_hangs, float(reach));
                // No tree holds what of a roof printed in loops the fill prints nothing of, see organic_roof_silent(),
                // but where a roof of the layer above lies within reach of it: it holds that roof there, as the trees
                // keep out of the roofs of their layer, and is held as every point of a roof is. Found of the islands
                // of the roof but what a base interface prints, as by hold_roof_lines(), near what hangs.
                if (roof_angles.empty() && ! hanging.empty()) {
                    Polygons outline = ! base_angles.empty() && ! base_roofs.empty() && ! base_roofs[l + 1].empty() ?
                        diff(roofs[l + 1], base_roofs[l + 1]) : roofs[l + 1];
                    const BoundingBox box = get_extents(hanging);
                    Polygons          around;
                    for (ExPolygon &island : union_ex(outline))
                        if (get_extents(island.contour).overlap(box))
                            append(around, to_polygons(std::move(island)));
                    Polygons silent = organic_roof_silent(around, width, roof_fill);
                    if (! silent.empty() && l + 2 < roofs.size() && ! roofs[l + 2].empty())
                        silent = diff(silent, offset(ClipperUtils::clip_clipper_polygons_with_subject_bbox(roofs[l + 2],
                            box.inflated(coord_t(reach) + SCALED_EPSILON)), float(reach)));
                    if (! silent.empty())
                        hanging = diff(hanging, silent);
                }
                grow_tips(hanging, float(reach));
            }
            if (! wall_load.empty())
                grow_tips(still_hangs(wall_hangs, float(width)), float(width));
            if (! solid_load.empty())
                grow_tips(still_hangs(solid_hangs, half), half);
            if (! tree_load.empty()) {
                // A part of a tree touching nothing that holds it stands on nothing, however near it lies: a tree going into
                // a wall whose way the model or a roof bars ends short of the wall, its last bead beside nothing. The paths
                // print a tree a quarter of a line into a wall beside it, and a wall that far beyond the material of its
                // body, see Printed: the end of a tree going into the wall touches it within that much, as where the wall
                // below lies a little farther out. The loops of two trees beside each other do not fuse: a tree touches
                // another where they meet. A part of a tree touches a roof only where it reaches over the roof, by more
                // than rounding leaves: a roof prints its lines inside its outline, and a tree keeps out of the roofs
                // of its layer, so beside one it touches the outline of the roof below where that goes on as far down.
                // And what it touches has to reach under the middle of the bead of each loop, unless the loop is fused
                // with a wall of its own layer: under the edge of the last loop only, as where the roof below reaches
                // out a little farther than the one beside it, the loop is a dot over nothing.
                NearPolygons walls_held;
                walls_held.append(walls_here.polygons);
                walls_held.append(grown_out);
                walls_held.grow = 0.25f * float(width);
                NearPolygons trees_held;
                trees_held.append(grown_in);
                trees_held.grow = float(SCALED_EPSILON);
                Polygons          hanging = still_hangs(tree_hangs, tree_cover);
                // The wall holds what a tree that went into it printed beside it on the layer above, see place_next.
                // Unlike a tree on this layer, what it printed there holds no other part within reach of it.
                if (! into_walls.empty())
                    hanging = diff(hanging, into_walls);
                std::vector<std::vector<TreeLoop>> loose(trees_above.size());
                const auto            touches = [&](const Polygons &shape) {
                    return trees_held.touch(shape) || walls_held.touch(shape) || roofs_held.touch(shape);
                };
                tbb::parallel_for(Range(0, trees_above.size()), [&](const Range &range) {
                    for (size_t i = range.begin(); i < range.end(); ++ i)
                        // Most stand on the tree they go on as.
                        for (TreeLoop &loop : tree_loops(trees_above[i]))
                            if (! touches(loop.middle) && ! (touches(loop.shape) && fused(loop))) {
                                loop.shape = intersection(loop.shape, here.inside);
                                loose[i].emplace_back(std::move(loop));
                            }
                });
                // Each of them gets its own, but where one grown for another reaches under the middle of its bead.
                NearPolygons grown;
                for (const std::vector<TreeLoop> &loops : loose)
                    for (const TreeLoop &loop : loops)
                        if (! grown.touch(loop.middle)) {
                            const size_t before = grown_in.size();
                            grow_tips(loop.shape, tree_cover);
                            grown.append(Polygons(grown_in.begin() + before, grown_in.end()));
                        }
                if (! grown.polygons.empty())
                    hanging = diff(hanging, offset(grown.polygons, tree_cover));
                grow_tips(hanging, tree_cover);
            }
        }
        // On the first layer the trees coming down onto it end in feet in its flange, and the tips grown on it start no
        // tree: they are lone feet.
        layer->inner_trees = union_(first ? grown_out : grown_in);
        if (first) {
            layer->lone_feet = union_(grown_in);
            append(grown_out, std::move(grown_in));
        }
        if (! grown_out.empty())
            layer->polygons = union_(layer->polygons, grown_out);
    }
}

// A tip with roofs on every layer over the first gets one more disc of roof on the bed, as it has no branch to print
// there, see RichInterfacePlacer::add_points_along_lines(). generate_raft_base() widens the body on the bed into a
// flange, which may cover the disc all the same, and cuts the roofs of the layer out of it: the disc would leave
// slivers of the flange beside it, and the layer above would lie on the sparse roof instead of the flange. The discs
// are placed once the bodies are done: whole where the flange, widened here as there, does not reach them, else what
// it leaves open but a rim narrower than two lines beside it, which prints with the flange: as roof it would print
// stubs of a line or two, and left out it would leave the roof over it overhanging the flange by as much. The interface
// layers on the bed are placed as the discs are where the flange is dense enough to hold a roof over it, see
// organic_take_bed_interfaces(). The flange widened here leaves out the feet in the first layer gap, see
// SupportGeneratorLayer::feet_in_gap: a disc over one prints as roof, cut out of the foot.
struct BedRoofsPrinted
{
    // The discs and the interfaces by the kind of roof, as they print by the flange of the body.
    std::vector<Polygons> roofs;
    // The rims the flange takes in, kept off the model as the flange.
    Polygons              rims;
};
static BedRoofsPrinted organic_bed_roofs_printed(const std::vector<BedRoof> &bed_roofs,
    const Polygons &first_body, const PrintObject &print_object, const SupportParameters &support_params)
{
    if (bed_roofs.empty())
        return {};
    const coord_t line_width = support_params.first_layer_flow.scaled_width();
    // The discs of tips side by side overlap: they are placed piece by piece, a piece of each kind of roof.
    std::vector<Polygons> discs(support_params.num_top_interface_layers + 1);
    BoundingBox           near;
    for (const BedRoof &roof : bed_roofs) {
        append(discs[roof.dtt_roof], roof.polygons);
        near.merge(get_extents(roof.polygons));
    }
    Polygons flange;
    if (! first_body.empty() && ! print_object.layers().empty()) {
        // As generate_raft_base() widens an Organic body without a raft, near the discs.
        const float expansion = std::max(0.f,
            float(scale_(print_object.config().raft_first_layer_expansion.value)) - float(scale_(EPSILON)));
        near.offset(2. * (double(expansion) + double(line_width)));
        flange = widen_support_first_layer(print_object, support_params,
            ClipperUtils::clip_clipper_polygons_with_subject_bbox(first_body, near), expansion, true);
    }
    BedRoofsPrinted printed;
    printed.roofs.resize(discs.size());
    for (size_t dtt_roof = 0; dtt_roof < discs.size(); ++ dtt_roof)
        for (ExPolygon &piece : union_ex(discs[dtt_roof])) {
            Polygons       disc      = to_polygons(std::move(piece));
            const Polygons near_disc = ClipperUtils::clip_clipper_polygons_with_subject_bbox(flange,
                get_extents(disc).inflated(3 * line_width));
            if (intersection(disc, near_disc).empty())
                append(printed.roofs[dtt_roof], std::move(disc));
            else {
                // Discs in a row merge narrower than two lines: only a rim beside the flange is left out.
                const Polygons open = diff(disc, near_disc);
                Polygons       roof = union_(opening(open, float(line_width)),
                    diff(open, offset(near_disc, 2.f * float(line_width))));
                append(printed.rims, diff(open, roof));
                append(printed.roofs[dtt_roof], std::move(roof));
            }
        }
    if (! printed.rims.empty())
        printed.rims = widen_support_first_layer(print_object, support_params, std::move(printed.rims), 0.f, true);
    return printed;
}

// The interface layers of the first layer lie on the bed under the roofs over them as the discs of the tips do, and are
// placed with them, see organic_bed_roofs_printed().
static void organic_take_bed_interfaces(const InterfacePlacer &interface_placer,
    SupportGeneratorLayersPtr &interface_layers, SupportGeneratorLayersPtr &base_interface_layers,
    std::vector<BedRoof> &bed_roofs)
{
    for (size_t dtt_roof = 1; dtt_roof <= interface_placer.support_parameters.num_top_interface_layers; ++ dtt_roof)
        if (SupportGeneratorLayersPtr &layers =
                interface_placer.is_top_base_interface(dtt_roof) ? base_interface_layers : interface_layers;
            ! layers.empty() && layers.front()->bottom_z < EPSILON) {
            bed_roofs.push_back({ std::move(layers.front()->polygons), dtt_roof });
            layers.erase(layers.begin());
        }
}

// Places the roofs on the bed in the first roof layers and returns the rims the flange takes in, see
// organic_bed_roofs_printed().
static Polygons organic_place_bed_roofs(const std::vector<BedRoof> &bed_roofs, const SupportGeneratorLayer *body,
    const PrintObject &print_object, const SupportParameters &support_params, const InterfacePlacer &interface_placer,
    SupportGeneratorLayerStorage &layer_storage, SupportGeneratorLayersPtr &top_contacts,
    SupportGeneratorLayersPtr &interface_layers, SupportGeneratorLayersPtr &base_interface_layers)
{
    static const Polygons none;
    BedRoofsPrinted printed = organic_bed_roofs_printed(bed_roofs,
        body != nullptr && body->bottom_z < EPSILON ? body->polygons : none, print_object, support_params);
    for (size_t dtt_roof = 0; dtt_roof < printed.roofs.size(); ++ dtt_roof) {
        const Polygons &placed = printed.roofs[dtt_roof];
        if (placed.empty())
            continue;
        SupportGeneratorLayersPtr &layers = dtt_roof == 0 ? top_contacts :
            interface_placer.is_top_base_interface(dtt_roof) ? base_interface_layers : interface_layers;
        if (layers.empty() || layers.front()->bottom_z > EPSILON)
            layers.insert(layers.begin(), &layer_allocate_unguarded(layer_storage,
                dtt_roof == 0 ? SupporLayerType::TopContact : SupporLayerType::TopInterface,
                interface_placer.slicing_parameters, interface_placer.config, 0));
        layers.front()->polygons = union_(layers.front()->polygons, placed);
    }
    // The discs of tips side by side and the interfaces overlap by the kind of roof, and are placed after
    // generate_interface_layers() cut the base interfaces of each layer by its contacts and interfaces.
    const auto on_bed = [](const SupportGeneratorLayersPtr &layers) {
        return layers.empty() || layers.front()->bottom_z > EPSILON ? nullptr : layers.front();
    };
    if (SupportGeneratorLayer *base = on_bed(base_interface_layers); base != nullptr && ! bed_roofs.empty())
        organic_cut_base_interface_on_bed(*base, on_bed(interface_layers), on_bed(top_contacts),
            support_params.support_material_flow.scaled_width());
    return std::move(printed.rims);
}

// A tip with roofs on every layer over the first has no branch to print the first layer: besides its disc of roof, see
// organic_place_bed_roofs(), it stands a circle of body of its radius there, which the flange widens round and which
// takes in the disc, so the second layer stands on the flange. The circles are kept off the model by the first layer
// gap, as generate_raft_base() keeps the flange. They join the bodies once the interface layers are made: taken in by
// the interface layers of a contact over them, they would print as roof, cut out of the flange of the bodies round
// them, leaving a ring of it, and the layer above would lie on the sparse roof instead of the flange. And they join
// once the layers above keep off the gap, see organic_keep_off_first_layer_gap(), which does not let them reach over
// it from the circles: a strip of a circle between the gap and a roof of the first layer may print nothing, as
// generate_raft_base() cuts the roofs out of the flange grown a little.
static Polygons organic_first_layer_tips(const PrintObject &print_object, const TreeModelVolumes &volumes,
    const TreeSupportSettings &config, const std::vector<SupportElements> &move_bounds,
    const SupportParameters &support_params)
{
    if (move_bounds.empty() || ! config.raft_layers.empty())
        return {};
    // A roof tip on the build plate may have no upper node to form a mesh with.
    Polygons first_layer_tips;
    for (const SupportElement &element : move_bounds.front()) {
        if (!element.parents.empty() || !element.state.to_buildplate ||
            !element.state.supports_roof || !element.state.result_on_layer_is_set())
            continue;
        const coord_t radius = support_element_radius(config, element);
        if (radius <= 0)
            continue;
        Polygon tip = make_circle_num_segments(radius, SUPPORT_TREE_CIRCLE_RESOLUTION);
        tip.translate(element.state.result_on_layer);
        first_layer_tips.emplace_back(std::move(tip));
    }
    if (first_layer_tips.empty())
        return {};
    first_layer_tips = diff_clipped(union_(first_layer_tips), volumes.getCollision(0, 0, true), ApplySafetyOffset::No);
    first_layer_tips = intersection(first_layer_tips, volumes.m_bed_area);
    if (! volumes.m_belt_floor.empty())
        first_layer_tips = diff(first_layer_tips, volumes.m_belt_floor.front());
    if (! print_object.layers().empty())
        first_layer_tips =
            widen_support_first_layer(print_object, support_params, std::move(first_layer_tips), 0.f, true);
    return first_layer_tips;
}

/*!
 * \brief Create the areas that need support.
 *
 * These areas are stored inside the given SliceDataStorage object.
 * \param storage The data storage where the mesh data is gotten from and
 * where the resulting support areas are stored.
 */
static void generate_support_areas(Print &print, TreeSupport* tree_support, const BuildVolume &build_volume, const std::vector<size_t> &print_object_ids, std::function<void()> throw_on_cancel)
{
    // Settings with the indexes of meshes that use these settings.
    std::vector<std::pair<TreeSupportSettings, std::vector<size_t>>> grouped_meshes = group_meshes(print, print_object_ids);
    if (grouped_meshes.empty())
        return;

    size_t counter = 0;

    // Process every mesh group. These groups can not be processed parallel, as the processing in each group is parallelized, and nested parallelization is disables and slow.
    for (std::pair<TreeSupportSettings, std::vector<size_t>> &processing : grouped_meshes)
    {
        // process each combination of meshes
        // this struct is used to easy retrieve setting. No other function except those in TreeModelVolumes and generate_initial_areas() have knowledge of the existence of multiple meshes being processed.
        //FIXME this is a copy
        // Contains config settings to avoid loading them in every function. This was done to improve readability of the code.
        const TreeSupportSettings &config = processing.first;
        BOOST_LOG_TRIVIAL(info) << "Processing support tree mesh group " << counter + 1 << " of " << grouped_meshes.size() << " containing " << grouped_meshes[counter].second.size() << " meshes.";
        auto t_start = std::chrono::high_resolution_clock::now();
#if 0
        std::vector<Polygons> exclude(num_support_layers);
        // get all already existing support areas and exclude them
        tbb::parallel_for(tbb::blocked_range<size_t>(0, num_support_layers),
            [&](const tbb::blocked_range<size_t> &range) {
            for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
                Polygons exlude_at_layer;
                append(exlude_at_layer, storage.support.supportLayers[layer_idx].support_bottom);
                append(exlude_at_layer, storage.support.supportLayers[layer_idx].support_roof);
                for (auto part : storage.support.supportLayers[layer_idx].support_infill_parts)
                    append(exlude_at_layer, part.outline);
                exclude[layer_idx] = union_(exlude_at_layer);
            }
        });
#endif
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
        m_progress_multiplier = 1.0 / double(grouped_meshes.size());
        m_progress_offset = counter == 0 ? 0 : TREE_PROGRESS_TOTAL * (double(counter) * m_progress_multiplier);
#endif // SLIC3R_TREESUPPORT_PROGRESS
        PrintObject &print_object = *print.get_object(processing.second.front());
        const size_t num_raft_layers_for_exclusions = config.raft_layers.size();
        std::vector<std::pair<coordf_t, coordf_t>> tree_layer_z_ranges;
        tree_layer_z_ranges.reserve(num_raft_layers_for_exclusions + print_object.layer_count());
        coordf_t previous_z = 0.;
        for (const coordf_t print_z : config.raft_layers) {
            tree_layer_z_ranges.emplace_back(previous_z, print_z);
            previous_z = print_z;
        }
        for (const Layer *layer : print_object.layers()) {
            tree_layer_z_ranges.emplace_back(layer->print_z - layer->height, layer->print_z);
        }
        // A tree is one continuous structure while "current filament" may
        // alternate between base and interface nozzles from layer to layer.
        // Planning against both masks prevents a locally valid layer from
        // forcing a branch through another possible nozzle's exclusion volume.
        std::vector<Polygons> exclusion_areas =
            support_exclusion_areas_for_layers(print_object, tree_layer_z_ranges, false);
        const bool tree_uses_interface_material = !config.raft_layers.empty() ||
            print_object.config().support_interface_top_layers.value > 0 ||
            number_of_support_interface_bottom_layers(print_object.config()) > 0;
        if (tree_uses_interface_material) {
            const std::vector<Polygons> interface_exclusion_areas =
                support_exclusion_areas_for_layers(print_object, tree_layer_z_ranges, true);
            for (size_t layer_idx = 0; layer_idx < exclusion_areas.size(); ++layer_idx) {
                append(exclusion_areas[layer_idx], interface_exclusion_areas[layer_idx]);
                exclusion_areas[layer_idx] = union_(exclusion_areas[layer_idx]);
            }
        }

        // Generator for model collision, avoidance and internal guide volumes.
        TreeModelVolumes volumes{ print_object, build_volume, config.maximum_move_distance, config.maximum_move_distance_slow, processing.second.front(),
#ifdef SLIC3R_TREESUPPORTS_PROGRESS
            m_progress_multiplier, m_progress_offset,
#endif // SLIC3R_TREESUPPORTS_PROGRESS
            exclusion_areas };

        //FIXME generating overhangs just for the first mesh of the group.
        assert(processing.second.size() == 1);

        std::vector<Polygons> roof_targets;
#if 1
        // use smart overhang detection
        std::vector<Polygons>        overhangs;
        tree_support->detect_overhangs();
        const int       num_raft_layers = int(config.raft_layers.size());
        const int       num_layers = int(print_object.layer_count()) + num_raft_layers;
        overhangs.resize(num_layers);
        roof_targets.resize(num_layers);
        for (size_t i = 0; i < print_object.layer_count(); i++) {
            for (ExPolygon& expoly : print_object.get_layer(i)->loverhangs) {
                Polygons polys = to_polygons(expoly);
                // Sharp-tail growth is a routing allowance. Preserve the real
                // overhang separately for the top contact material domain.
                append(roof_targets[i + num_raft_layers], polys);
                if (tree_support->overhang_types[&expoly] == TreeSupport::SharpTail) { polys = offset(polys, scale_(0.2));
                }
                append(overhangs[i + num_raft_layers], polys);
            }
        }
        // add vertical enforcer points
        std::vector<float> zs = zs_from_layers(print_object.layers());
        Polygon            base_circle = make_circle(scale_(0.5), SUPPORT_TREE_CIRCLE_RESOLUTION);
        for (auto &pt_and_normal :tree_support->m_vertical_enforcer_points) {
            auto pt     = pt_and_normal.first;
            auto normal = pt_and_normal.second; // normal seems useless
            auto iter   = std::lower_bound(zs.begin(), zs.end(), pt.z());
            if (iter != zs.end()) {
                size_t layer_nr = iter - zs.begin();
                if (layer_nr > 0 && layer_nr < print_object.layer_count()) {
                    Polygon circle = base_circle;
                    circle.translate(to_2d(pt).cast<coord_t>());
                    roof_targets[layer_nr + num_raft_layers].push_back(circle);
                    overhangs[layer_nr + num_raft_layers].emplace_back(std::move(circle));
                }
            }
        }
#else
        std::vector<Polygons>        overhangs = generate_overhangs(config, *print.get_object(processing.second.front()), throw_on_cancel);
        roof_targets = overhangs;
#endif
        // ### Precalculate avoidances, collision etc.
        size_t num_support_layers = precalculate(print, overhangs, processing.first, processing.second, volumes, throw_on_cancel);
        bool   has_support = num_support_layers > 0;
        bool   has_raft    = config.raft_layers.size() > 0;
        num_support_layers = std::max(num_support_layers, config.raft_layers.size());

        if (num_support_layers == 0)
            continue;

        SupportParameters            support_params(print_object);
        support_params.with_sheath = true;
// Don't override the support density of tree supports, as the support density is used for raft.
// The trees will have the density zeroed in tree_supports_generate_paths()
//        support_params.support_density = 0;


        SupportGeneratorLayerStorage layer_storage;
        SupportGeneratorLayersPtr    top_contacts;
        SupportGeneratorLayersPtr    bottom_contacts;
        SupportGeneratorLayersPtr    interface_layers;
        SupportGeneratorLayersPtr    base_interface_layers;
        SupportGeneratorLayersPtr    intermediate_layers(num_support_layers, nullptr);
        if (support_params.has_top_contacts || has_raft)
            top_contacts.assign(num_support_layers, nullptr);
        if (support_params.has_bottom_contacts)
            bottom_contacts.assign(num_support_layers, nullptr);
        if (support_params.has_interfaces() || has_raft)
            interface_layers.assign(num_support_layers, nullptr);
        if (support_params.has_base_interfaces() || has_raft)
            base_interface_layers.assign(num_support_layers, nullptr);

        auto remove_undefined_layers = [&bottom_contacts, &top_contacts, &interface_layers, &base_interface_layers, &intermediate_layers]() {
            auto doit = [](SupportGeneratorLayersPtr& layers) {
                layers.erase(std::remove_if(layers.begin(), layers.end(), [](const SupportGeneratorLayer* ptr) { return ptr == nullptr; }), layers.end());
            };
            doit(bottom_contacts);
            doit(top_contacts);
            doit(interface_layers);
            doit(base_interface_layers);
            doit(intermediate_layers);
        };

        InterfacePlacer              interface_placer{
            print_object.slicing_parameters(), support_params, config,
            // Outputs
            layer_storage, top_contacts, interface_layers, base_interface_layers };
        // The discs of roof on the bed under the tips, see organic_place_bed_roofs().
        std::vector<BedRoof>         bed_roofs;

        if (has_support) {
            auto t_precalc = std::chrono::high_resolution_clock::now();

            // value is the area where support may be placed. As this is calculated in CreateLayerPathing it is saved and reused in draw_areas
            std::vector<SupportElements> move_bounds(num_support_layers);

            // ### Place tips of the support tree
            for (size_t mesh_idx : processing.second)
                generate_initial_areas(*print.get_object(mesh_idx), volumes, config, overhangs, roof_targets,
                    move_bounds, interface_placer, bed_roofs, throw_on_cancel);
            auto t_gen = std::chrono::high_resolution_clock::now();


            // ### Propagate the influence areas downwards. This is an inherently serial operation.
            print.set_status(60, _L("Generating support"));
            create_layer_pathing(volumes, config, move_bounds, throw_on_cancel);
            auto t_path = std::chrono::high_resolution_clock::now();

            // ### Set a point in each influence area
            create_nodes_from_area(volumes, config, move_bounds, throw_on_cancel);
            auto t_place = std::chrono::high_resolution_clock::now();

            // ### draw these points as circles
            // this new function give correct result when raft is also enabled
            organic_draw_branches(
                *print.get_object(processing.second.front()), volumes, config, move_bounds,
                bottom_contacts, top_contacts, interface_placer, intermediate_layers, layer_storage,
                throw_on_cancel);
            // The circles under the roof tips on the bed, which join the bodies further on.
            const Polygons first_layer_tips =
                organic_first_layer_tips(print_object, volumes, config, move_bounds, support_params);
            // The branches are drawn, and nothing below reads the influence areas.
            move_bounds.clear();
            throw_on_cancel();
            // On a belt the first layer is no flange, see generate_raft_base(): the discs on it are roofs as any other.
            if (! volumes.m_belt_floor.empty()) {
                for (BedRoof &roof : bed_roofs)
                    interface_placer.add_roof_unguarded(std::move(roof.polygons), 0, roof.dtt_roof);
                bed_roofs.clear();
            }

            //tree_support->move_bounds_to_contact_nodes(move_bounds, print_object, config);

            remove_undefined_layers();

            std::tie(interface_layers, base_interface_layers) = generate_interface_layers(print_object.config(), support_params,
                bottom_contacts, top_contacts, interface_layers, base_interface_layers, intermediate_layers, layer_storage);
            {
                const SlicingParameters &slicing_params = print_object.slicing_parameters();
                // A hollow base leaves the inside of a body open, under a roof and over the gaps between trunks merging
                // into it going up.
                const SupportMaterialPattern base   = print_object.config().support_base_pattern.value;
                const bool                   hollow = base == smpDefault || base == smpNone;
                // The bodies, the roofs printed on them and the model by layer, up to the layer above the top body. The
                // model comes with the gaps above and below it, which cut the bodies out where they pass it.
                SupportGeneratorLayersPtr bodies(num_support_layers + 1, nullptr);
                std::vector<Polygons>     roofs(bodies.size());
                std::vector<Polygons>     model_of(bodies.size());
                // The model with the least gap the branches keep from it. Where the support may not rest on the model, its
                // gap narrowed would not open what the wider gap closes, a slot between walls, see
                // organic_limit_body_growth(). The inner trees keep out of it inside their bodies, and may stand on the
                // model within it where the support may, see organic_grow_trees_inside_hollow_bodies().
                std::vector<Polygons>     model_near_of(bodies.size());
                // The gap of the first layer on the bed, which the feet of the inner trees keep off as well.
                Polygons                  first_layer_gap;
                const std::vector<Polygons> no_model_near;
                const auto layer_of = [&slicing_params, &config](coordf_t z) {
                    return size_t(std::max(0, int(layer_idx_floor(slicing_params, config, z + EPSILON))));
                };
                for (SupportGeneratorLayer *body : intermediate_layers)
                    if (body != nullptr)
                        if (const size_t idx = layer_of(body->print_z); idx < bodies.size()) {
                            bodies[idx]        = body;
                            model_of[idx]      = volumes.getCollision(0, LayerIndex(idx), false);
                            model_near_of[idx] = volumes.getCollision(0, LayerIndex(idx), true);
                        }
                // Without a raft the first layer widens into a flange, on a belt it does not.
                const bool flange = volumes.m_belt_floor.empty() && slicing_params.raft_layers() == 0 &&
                    ! print_object.layers().empty();
                // The model of the first layer, the gap the flange keeps from it, and how far going up the layers above
                // come nearer to the model again, see organic_keep_off_first_layer_gap(): as fast as the limit of the
                // growth lets a body follow on any layer, so without the lean near the bed.
                const Polygons first_model = flange ? to_polygons(print_object.layers().front()->lslices) : Polygons();
                const coord_t  first_gap   = flange ? scaled<coord_t>(support_params.gap_xy_first_layer) : 0;
                const coord_t  gap_rate    = config.support_rests_on_model ?
                    std::max(config.support_line_width / 2, config.maximum_move_distance) :
                    config.branch_lean(config.layer_start_bp_radius);
                // The holes are filled beside the roofs, and the bodies kept whole follow going down, but for the
                // lowest layers, which wait for the gap of the first one.
                std::optional<OrganicWholeBodies> whole;
                std::function<void()>             start_whole;
                std::function<void(size_t)>       keep_whole;
                if (hollow && volumes.m_belt_floor.empty()) {
                    whole.emplace(bodies, organic_whole_move(config.maximum_move_distance, config.support_line_width),
                        config.support_line_width, throw_on_cancel);
                    start_whole = [&] { whole->start(model_of, first_model, first_gap, gap_rate); };
                    keep_whole  = [&whole](const size_t i) { whole->go_down_to(i); };
                }
                organic_remove_roofs_inside_branches(top_contacts, interface_layers, base_interface_layers,
                    intermediate_layers, config.support_line_width, support_params.top_interface_density < 1.,
                    support_params.own_interface_filament, [&] {
                        organic_fill_covered_holes(bodies, model_of, config.support_line_width, hollow,
                            throw_on_cancel, start_whole, keep_whole);
                    });
                throw_on_cancel();
                // The interfaces on the bed give way to the flange where its lines hold the roof over them: where they
                // leave no more open between them, see organic_fill_first_layer(), than half the width of a line of the
                // roof, which so lies on them by about half wherever it runs.
                const Flow  &line    = support_params.first_layer_flow;
                const double density = 0.01 * print_object.config().raft_first_layer_density.value;
                const double open    = 0.5 * support_params.support_material_interface_flow.width();
                if (flange && line.spacing() <= density * (line.width() + open) + EPSILON)
                    organic_take_bed_interfaces(interface_placer, interface_layers, base_interface_layers, bed_roofs);
                const std::vector<double> roof_angles    = organic_roof_angles(print_object, support_params);
                const coord_t             roof_loop_clip = organic_roof_loop_clip(support_params);
                // The lines of the roofs: with no top interface layers a contact prints with the lines of
                // the base, see generate_support_toolpaths().
                const Flow &roof_flow = support_params.num_top_interface_layers > 0 ?
                    support_params.support_material_interface_flow : support_params.support_material_flow;
                // The roofs of each layer, and its roof layers for organic_keep_off_first_layer_gap() below.
                std::vector<SupportGeneratorLayersPtr> roof_layers(bodies.size());
                for (const SupportGeneratorLayersPtr *layers :
                     { &top_contacts, &interface_layers, &base_interface_layers })
                    for (SupportGeneratorLayer *roof : *layers)
                        if (roof != nullptr)
                            if (const size_t idx = layer_of(roof->print_z); idx < roofs.size()) {
                                roof_layers[idx].push_back(roof);
                                append(roofs[idx], roof->polygons);
                            }
                // The first layer on the bed keeps its gap from the model, see generate_raft_base(), and the layers
                // above stand on it, keeping off the gap as the bodies do off the room the model leaves, see
                // organic_limit_body_growth(), which holds the gap as the model of the first layer.
                if (flange) {
                    // The roofs on the bed hold the roofs over them as the roofs of the first layer do, though they are
                    // placed later, see organic_place_bed_roofs(). The rims the flange takes in hold them in this pass
                    // only, as they print as flange.
                    Polygons first_body = bodies.front() != nullptr && bodies.front()->bottom_z < EPSILON ?
                        bodies.front()->polygons : Polygons{};
                    append(first_body, first_layer_tips);
                    BedRoofsPrinted printed =
                        organic_bed_roofs_printed(bed_roofs, first_body, print_object, support_params);
                    for (Polygons &roof : printed.roofs)
                        append(roofs.front(), std::move(roof));
                    first_layer_gap = organic_keep_off_first_layer_gap(bodies, roof_layers, roofs, printed.rims,
                        first_model, first_gap, config.support_line_width, gap_rate, roof_flow.scaled_width(),
                        // The outlines its lines miss print as high as the first layer.
                        std::max(config.layer_height, scaled<coord_t>(slicing_params.first_print_layer_height)),
                        roof_loop_clip, ! roof_angles.empty());
                    append(model_of.front(), first_layer_gap);
                }
                // The circles join the first layer now, see organic_first_layer_tips().
                if (! first_layer_tips.empty()) {
                    if (bodies.front() == nullptr) {
                        bodies.front() = &layer_allocate_unguarded(layer_storage, SupporLayerType::Base, slicing_params,
                            config, 0);
                        intermediate_layers.insert(intermediate_layers.begin(), bodies.front());
                        append(model_of.front(), volumes.getCollision(0, 0, false));
                        model_near_of.front() = volumes.getCollision(0, 0, true);
                    }
                    bodies.front()->polygons = union_(bodies.front()->polygons, first_layer_tips);
                }
                // A roof is to lie no farther from the material below than a line across the gap of the base, see
                // organic_base_span().
                const coord_t reach = coord_t(0.5 * double(organic_base_span(print_object) + config.support_line_width));
                // The first layer on the bed grows as generate_raft_base() grows it.
                const coord_t first_layer_expansion = volumes.m_belt_floor.empty() &&
                        print_object.slicing_parameters().raft_layers() == 0 ?
                    std::max(coord_t(0), scaled<coord_t>(print_object.config().raft_first_layer_expansion.value)) : 0;
                // The model a body stands on, see organic_model_under(). The limit of the growth asks for it by layer,
                // the flares near their bodies, a layer after another and a dry run after another, and what it is found
                // from is kept, see OrganicModelUnderCache: for all layers from the start, as roofs far apart ask for
                // it side by side, never for the same layer, see organic_widen_bodies_under_roofs().
                std::function<Polygons(size_t, const BoundingBox &)> model_under;
                OrganicModelUnderCache                                model_under_cache;
                if (config.support_rests_on_model) {
                    model_under_cache.resize(bodies.size(), print_object.layer_count());
                    model_under = [&print_object, &volumes, &config, &model_under_cache](const size_t layer_idx,
                                      const BoundingBox &box) {
                        return organic_model_under(print_object, volumes, config, layer_idx, box, &model_under_cache);
                    };
                }
                // A branch angle steeper than half a line a layer moves the walls by more, as it is set to, and so does
                // one steeper than a layer height a layer where a hollow body narrows at fine layers, see
                // organic_wall_step(). The angle is clamped just short of 90 degrees, so the move is finite but may be
                // very large. A hollow body is kept whole over its trunks as well, which on a belt, where the floor
                // slopes, would stand it over the floor, and narrows by a step a layer at most, a layer height at fine
                // layers.
                if (volumes.m_belt_floor.empty()) {
                    const std::vector<Polygons> &near_model =
                        config.support_rests_on_model ? no_model_near : model_near_of;
                    const auto lean = [&config](const size_t i) { return config.branch_lean(LayerIndex(i)); };
                    if (hollow) {
                        organic_limit_hollow_bodies(bodies, roofs, model_of, config.support_rests_on_model,
                            config.support_line_width, config.maximum_move_distance,
                            organic_wall_step(config.layer_height, config.support_line_width,
                                config.maximum_move_distance),
                            first_layer_expansion, near_model, throw_on_cancel, model_under, &*whole, lean);
                        whole.reset();
                    } else
                        organic_limit_body_growth(bodies, roofs, model_of, config.support_rests_on_model,
                            config.support_line_width, config.maximum_move_distance, false, near_model,
                            throw_on_cancel, model_under, {}, {}, lean);
                }
                throw_on_cancel();
                // Where the bodies print in the place of the contacts.
                std::vector<Polygons> in_contacts;
                if (hollow) {
                    in_contacts = organic_leave_out_silent_roofs(bodies, roof_layers, roofs, config.support_line_width,
                        roof_flow.scaled_width(), config.layer_height, roof_loop_clip, ! roof_angles.empty(),
                        support_params.own_interface_filament);
                    for (SupportGeneratorLayersPtr *layers :
                         { &top_contacts, &interface_layers, &base_interface_layers })
                        layers->erase(std::remove_if(layers->begin(), layers->end(),
                            [](const SupportGeneratorLayer *layer) {
                                return layer == nullptr || layer->polygons.empty();
                            }), layers->end());
                }
                // A base interface under a roof printed in loops prints lines, where the model does not cut its stack
                // short before it.
                const std::vector<double> base_angles = organic_base_roof_angles(print_object, support_params);
                std::vector<Polygons>     base_roofs;
                if (! base_angles.empty()) {
                    base_roofs.resize(bodies.size());
                    for (const SupportGeneratorLayer *roof : base_interface_layers)
                        if (roof != nullptr)
                            if (const size_t idx = layer_of(roof->print_z); idx < base_roofs.size())
                                append(base_roofs[idx], roof->polygons);
                }
                // What lies under a roof but support: that model, over a bottom contact the model under the contact,
                // see organic_model_under_contact(), and under the raft contact the raft, which generate_raft_base()
                // lays once the bodies are done. The limit of the growth counts the last two for nothing: at fine
                // layers a body grown out over them would be reached from below, on the layer left bare under the
                // interface or to the raft, see organic_reach_tops().
                std::vector<const Polygons *> contact_of(bodies.size(), nullptr);
                for (const SupportGeneratorLayer *contact : bottom_contacts)
                    if (const size_t idx = layer_of(contact->print_z); idx < contact_of.size())
                        contact_of[idx] = &contact->polygons;
                const bool     on_raft      = print_object.has_raft() && print_object.layer_count() > 0;
                const size_t   raft_contact = on_raft ? layer_of(slicing_params.raft_contact_top_z) : 0;
                const Polygons raft_area    = on_raft ? raft_contact_area(print_object) : Polygons();
                std::function<Polygons(size_t, const BoundingBox &)> roof_rest;
                if (model_under || on_raft)
                    roof_rest = [&](const size_t layer_idx, const BoundingBox &box) {
                        Polygons under = model_under ? model_under(layer_idx, box) : Polygons();
                        if (layer_idx < contact_of.size() && contact_of[layer_idx] != nullptr)
                            append(under, organic_model_under_contact(print_object, volumes, config, layer_idx, box,
                                *contact_of[layer_idx], &model_under_cache));
                        if (on_raft && layer_idx + 1 == raft_contact)
                            append(under, ClipperUtils::clip_clipper_polygons_with_subject_bbox(raft_area, box));
                        return under;
                    };
                // On a belt the bodies grow as they are, as above.
                organic_widen_bodies_under_roofs(bodies, roofs, model_of, roof_rest, volumes.m_belt_floor.empty(),
                    config.support_line_width, config.min_radius, config.maximum_move_distance, reach, roof_angles,
                    throw_on_cancel, base_roofs, base_angles, first_layer_expansion,
                    support_params.first_layer_flow.scaled_width(), config.layer_height, roof_loop_clip,
                    roof_flow.scaled_width(), hollow);
                throw_on_cancel();
                // At fine layers a top leaning out farther than the step a layer is reached from below.
                if (hollow && volumes.m_belt_floor.empty() &&
                    organic_fine_layers(config.layer_height, config.support_line_width))
                    organic_reach_tops(bodies, roofs, model_of, config.support_rests_on_model,
                        config.support_line_width, organic_wall_step(config.layer_height, config.support_line_width,
                        config.maximum_move_distance), throw_on_cancel, model_under);
                model_under_cache = OrganicModelUnderCache();
                // Without top interface layers no roof holds an overhang: a body beside a bottom interface holds it
                // itself, and the layer above, which needs nothing of that body, does not tell.
                if (hollow && support_params.num_top_interface_layers > 0 && support_params.top_interface_density < 1.)
                    organic_end_bodies_at_sparse_roofs(bodies, roofs, in_contacts, config.support_line_width,
                        support_params.own_interface_filament, throw_on_cancel);
                if (hollow && support_params.base_interface_density() >= 1. && ! base_interface_layers.empty()) {
                    SupportGeneratorLayersPtr base_interface_of(bodies.size(), nullptr);
                    for (SupportGeneratorLayer *roof : base_interface_layers)
                        if (roof != nullptr)
                            if (const size_t idx = layer_of(roof->print_z); idx < bodies.size())
                                base_interface_of[idx] = roof;
                    organic_take_narrow_base_interfaces(bodies, base_interface_of, roofs, base_roofs,
                        config.support_line_width, print_object.slicing_parameters().raft_contact_top_z);
                    base_interface_layers.erase(std::remove_if(base_interface_layers.begin(),
                        base_interface_layers.end(), [](const SupportGeneratorLayer *layer) {
                            return layer == nullptr || layer->polygons.empty();
                        }), base_interface_layers.end());
                }
                if (hollow) {
                    organic_grow_trees_inside_hollow_bodies(bodies, roofs, model_of, config, reach,
                        support_params.first_layer_flow.scaled_width(), roof_angles, throw_on_cancel, base_roofs,
                        base_angles, model_near_of, roof_loop_clip, roof_flow.scaled_width(),
                        volumes.getSupportBlockers(), first_layer_gap);
                    // On a belt the first layer is no flange on the bed, see generate_support_toolpaths(): a lone foot is
                    // printed as the feet of the trees are.
                    if (! volumes.m_belt_floor.empty())
                        for (SupportGeneratorLayer *body : bodies)
                            if (body != nullptr && ! body->lone_feet.empty()) {
                                body->inner_trees = union_(body->inner_trees, body->lone_feet);
                                body->lone_feet.clear();
                            }
                }
            }

            auto t_draw = std::chrono::high_resolution_clock::now();
            auto dur_pre_gen = 0.001 * std::chrono::duration_cast<std::chrono::microseconds>(t_precalc - t_start).count();
            auto dur_gen = 0.001 * std::chrono::duration_cast<std::chrono::microseconds>(t_gen - t_precalc).count();
            auto dur_path = 0.001 * std::chrono::duration_cast<std::chrono::microseconds>(t_path - t_gen).count();
            auto dur_place = 0.001 * std::chrono::duration_cast<std::chrono::microseconds>(t_place - t_path).count();
            auto dur_draw = 0.001 * std::chrono::duration_cast<std::chrono::microseconds>(t_draw - t_place).count();
            auto dur_total = 0.001 * std::chrono::duration_cast<std::chrono::microseconds>(t_draw - t_start).count();
            BOOST_LOG_TRIVIAL(info) <<
                "Total time used creating Tree support for the currently grouped meshes: " << dur_total << " ms. "
                "Different subtasks:\nCalculating Avoidance: " << dur_pre_gen << " ms "
                "Creating inital influence areas: " << dur_gen << " ms "
                "Influence area creation: " << dur_path << "ms "
                "Placement of Points in InfluenceAreas: " << dur_place << "ms "
                "Drawing result as support " << dur_draw << " ms";
    //        if (config.branch_radius==2121)
    //            BOOST_LOG_TRIVIAL(error) << "Why ask questions when you already know the answer twice.\n (This is not a real bug, please dont report it.)";
        } else if (generate_raft_contact(print_object, config, interface_placer) >= 0) {
            remove_undefined_layers();
        } else
            // No raft.
            continue;

        // Produce the support G-code.
        const Polygons rims = organic_place_bed_roofs(bed_roofs,
            intermediate_layers.empty() ? nullptr : intermediate_layers.front(), print_object, support_params,
            interface_placer, layer_storage, top_contacts, interface_layers, base_interface_layers);
        SupportGeneratorLayersPtr raft_layers = generate_raft_base(print_object, support_params, print_object.slicing_parameters(), top_contacts, interface_layers, base_interface_layers, intermediate_layers, layer_storage);
        // The flange generate_raft_base() widened takes in the rims left out of the discs, but where roofs print.
        if (SupportGeneratorLayer *flange = intermediate_layers.empty() ? nullptr : intermediate_layers.front();
            ! rims.empty() && flange != nullptr && flange->bottom_z < EPSILON) {
            Polygons roofs_on_bed;
            for (const SupportGeneratorLayersPtr *layers : { &top_contacts, &interface_layers, &base_interface_layers })
                if (! layers->empty() && layers->front()->bottom_z < EPSILON)
                    append(roofs_on_bed, layers->front()->polygons);
            flange->polygons = union_(flange->polygons, diff(rims, roofs_on_bed));
        }
        trim_support_layers_by_exclusion_volumes(
            print_object, raft_layers, bottom_contacts, top_contacts, intermediate_layers,
            interface_layers, base_interface_layers);
        SupportGeneratorLayersPtr layers_sorted = generate_support_layers(print_object, raft_layers, bottom_contacts, top_contacts, intermediate_layers, interface_layers, base_interface_layers);

        // BBS: This is a hack to avoid the support being generated outside the bed area. See #4769.
        tbb::parallel_for_each(layers_sorted.begin(), layers_sorted.end(), [&](SupportGeneratorLayer *layer) {
            if (layer) {
                layer->polygons = intersection(layer->polygons, volumes.m_bed_area);
                if (! layer->inner_trees.empty())
                    layer->inner_trees = intersection(layer->inner_trees, volumes.m_bed_area);
                if (! layer->lone_feet.empty())
                    layer->lone_feet = intersection(layer->lone_feet, volumes.m_bed_area);
            }
        });

        // Belt floor: clip ALL organic support layers (including intermediate/base
        // fill) against the belt surface.  The branch slices were already clipped
        // in organic_draw_branches(), but intermediate layers generated between
        // branches and the build plate need clipping too.
        // Compute the belt floor polygon directly from each layer's print_z
        // rather than mapping to a layer index (avoids index mismatch issues).
        {
            const auto &sp   = print_object.slicing_parameters();
            const auto &pcfg = print_object.print()->config();
            BeltFloorContext ctx;
            ctx.init_local(sp, pcfg, print_object.belt_global_z_offset());
            if (ctx.is_active()) {
                tbb::parallel_for_each(layers_sorted.begin(), layers_sorted.end(), [&](SupportGeneratorLayer *layer) {
                    if (!layer)
                        return;
                    layer->polygons = diff(layer->polygons, ctx.surface_polygon(layer->print_z));
                    if (! layer->inner_trees.empty())
                        layer->inner_trees = diff(layer->inner_trees, ctx.surface_polygon(layer->print_z));
                    if (! layer->lone_feet.empty())
                        layer->lone_feet = diff(layer->lone_feet, ctx.surface_polygon(layer->print_z));
                });
            }
        }

        print.set_status(69, _L("Generating support"));
        generate_support_toolpaths(print_object.support_layers(), print_object.config(), support_params, print_object.slicing_parameters(),
            raft_layers, bottom_contacts, top_contacts, intermediate_layers, interface_layers, base_interface_layers);
        // A crumb of support standing on nothing, left where a loop or a wall is cut short, is dropped, and so is a
        // larger part that holds nothing. Should others still stand on nothing, the heights of the first few such parts
        // tell where to look.
        std::vector<coordf_t> floating;
        bool                  read_model = true;
        remove_floating_support_crumbs(print_object, scaled<double>(1.) * support_params.support_material_flow.scaled_width(),
            &floating, &read_model);
        print_object.set_organic_support_read_model(read_model);
        organic_update_support_warning(print_object, std::move(floating));

        auto t_end = std::chrono::high_resolution_clock::now();
        BOOST_LOG_TRIVIAL(info) << "Total time of organic tree support: " << 0.001 * std::chrono::duration_cast<std::chrono::microseconds>(t_end - t_start).count() << " ms";
 #if 0
//#ifdef SLIC3R_DEBUG
        {
            static int iRun = 0;
            ++ iRun;
            size_t layer_id = 0;
            for (int i = 0; i < int(layers_sorted.size());) {
                // Find the last layer with roughly the same print_z, find the minimum layer height of all.
                // Due to the floating point inaccuracies, the print_z may not be the same even if in theory they should.
                int j = i + 1;
                coordf_t zmax = layers_sorted[i]->print_z + EPSILON;
                bool empty = layers_sorted[i]->polygons.empty();
                for (; j < layers_sorted.size() && layers_sorted[j]->print_z <= zmax; ++j)
                    if (!layers_sorted[j]->polygons.empty())
                        empty = false;
                if (!empty) {
                    export_print_z_polygons_to_svg(
                        debug_out_path("support-%d-%lf.svg", iRun, layers_sorted[i]->print_z).c_str(),
                        layers_sorted.data() + i, j - i);
                    export_print_z_polygons_and_extrusions_to_svg(
                        debug_out_path("support-w-fills-%d-%lf.svg", iRun, layers_sorted[i]->print_z).c_str(),
                        layers_sorted.data() + i, j - i,
                        *print_object.support_layers()[layer_id]);
                    ++layer_id;
                }
                i = j;
            }
        }
#endif /* SLIC3R_DEBUG */

        ++ counter;
    }

//   storage.support.generated = true;
}

void recover_pending_branch_roofs(
    InterfacePlacer        &interface_placer,
    const std::vector<const SupportElement*> &branch_path,
    const LayerIndex        layer_begin,
    std::vector<Polygons>  &slices)
{
    if (! interface_placer.support_parameters.has_top_contacts)
        return;

    for (auto it = branch_path.rbegin(); it != branch_path.rend(); ++ it) {
        const SupportElement &el = **it;
        if (! el.state.has_pending_roof_recovery())
            break;

        const LayerIndex slice_idx = el.state.layer_idx - layer_begin;
        if (slice_idx < 0 || slice_idx >= LayerIndex(slices.size()))
            continue;
        if (slices[size_t(slice_idx)].empty())
            continue;
        if (el.state.roof_recovery_dtt > interface_placer.support_parameters.num_top_interface_layers)
            continue;

        // The slices of a path leaving a junction sideways also hold the round end of the junction,
        // up to the tip for a wide trunk. Only the part swept by this element since the layer below
        // becomes roof, the rest stays branch body. The first element of a path is the junction.
        const auto below = std::next(it);
        const bool sweep = below != branch_path.rend() && std::next(below) != branch_path.rend();
        const Polyline axis{ sweep ? (*below)->state.result_on_layer : el.state.result_on_layer, el.state.result_on_layer };
        Polygons &slice = slices[size_t(slice_idx)];
        Polygons roof = intersection(slice,
            offset(axis, float(support_element_radius(interface_placer.config, el)), jtRound, SCALED_EPSILON, etOpenRound));
        if (roof.empty())
            continue;
        slice = diff(slice, roof);
        interface_placer.add_roof(std::move(roof), el.state.layer_idx, el.state.roof_recovery_dtt);
    }
}

// Organic specific: Smooth branches and produce one cumulative mesh to be sliced.
void organic_draw_branches(
    PrintObject                     &print_object,
    TreeModelVolumes                &volumes, 
    const TreeSupportSettings       &config,
    std::vector<SupportElements>    &move_bounds,

    // I/O:
    SupportGeneratorLayersPtr       &bottom_contacts,
    SupportGeneratorLayersPtr       &top_contacts,
    InterfacePlacer                 &interface_placer,

    // Output:
    SupportGeneratorLayersPtr       &intermediate_layers,
    SupportGeneratorLayerStorage    &layer_storage,

    std::function<void()>            throw_on_cancel)
{
    // All SupportElements are put into a layer independent storage to improve parallelization.
    std::vector<std::pair<SupportElement*, int>> elements_with_link_down;
    std::vector<size_t>                          linear_data_layers;
    {
        std::vector<std::pair<SupportElement*, int>> map_downwards_old;
        std::vector<std::pair<SupportElement*, int>> map_downwards_new;
        linear_data_layers.emplace_back(0);
        for (LayerIndex layer_idx = 0; layer_idx < LayerIndex(move_bounds.size()); ++ layer_idx) {
            SupportElements *layer_above = layer_idx + 1 < LayerIndex(move_bounds.size()) ? &move_bounds[layer_idx + 1] : nullptr;
            map_downwards_new.clear();
            std::sort(map_downwards_old.begin(), map_downwards_old.end(), [](auto& l, auto& r) { return l.first < r.first;  });
            SupportElements &layer = move_bounds[layer_idx];
            for (size_t elem_idx = 0; elem_idx < layer.size(); ++ elem_idx) {
                SupportElement &elem = layer[elem_idx];
                int child = -1;
                if (layer_idx > 0) {
                    auto it = std::lower_bound(map_downwards_old.begin(), map_downwards_old.end(), &elem, [](auto& l, const SupportElement* r) { return l.first < r; });
                    if (it != map_downwards_old.end() && it->first == &elem) {
                        child = it->second;
                        // Only one link points to a node above from below.
                        assert(!(++it != map_downwards_old.end() && it->first == &elem));
                    }
#ifndef NDEBUG
                    {
                        const SupportElement *pchild = child == -1 ? nullptr : &move_bounds[layer_idx - 1][child];
                        assert(pchild ? pchild->state.result_on_layer_is_set() : elem.state.target_height > layer_idx);
                    }
#endif // NDEBUG
                }
                for (int32_t parent_idx : elem.parents) {
                    SupportElement &parent = (*layer_above)[parent_idx];
                    if (parent.state.result_on_layer_is_set())
                        map_downwards_new.emplace_back(&parent, elem_idx);
                }

                elements_with_link_down.push_back({ &elem, int(child) });
            }
            std::swap(map_downwards_old, map_downwards_new);
            linear_data_layers.emplace_back(elements_with_link_down.size());
        }
    }

    throw_on_cancel();

    // Reduce memory footprint. The smoothing and the drawing below read only the collisions and the placeable areas of radius 0, which this keeps.
    volumes.clear_all_but_object_collision();

    organic_smooth_branches_avoid_collisions(print_object, volumes, config, move_bounds, elements_with_link_down, linear_data_layers, throw_on_cancel);

    // Unmark all nodes.
    for (SupportElements &elements : move_bounds)
        for (SupportElement &element : elements)
            element.state.marked = false;

    // Traverse all nodes, generate tubes.
    // Traversal stack with nodes and their current parent

    struct Branch {
        std::vector<const SupportElement*> path;
        bool                               has_root{ false };
        bool                               has_tip { false };
    };

    struct Slice {
        Polygons polygons;
        Polygons bottom_contacts;
        size_t   num_branches{ 0 };
    };

    struct BranchSlices {
        LayerIndex             layer_begin{ 0 };
        std::vector<Polygons>  slices;
        std::vector<Polygons>  bottom_contacts;
    };

    struct Tree {
        std::vector<Branch>  branches;

        std::vector<Slice>   slices;
        LayerIndex           first_layer_id{ -1 };
    };

    std::vector<Tree>        trees;

    struct TreeVisitor {
        static void visit_recursive(std::vector<SupportElements> &move_bounds, SupportElement &start_element, Tree &out) {
            assert(! start_element.state.marked && ! start_element.parents.empty());
            // Collect elements up to a bifurcation above.
            start_element.state.marked = true;
            // For each branch bifurcating from this point:
            //SupportElements &layer       = move_bounds[start_element.state.layer_idx];
            SupportElements &layer_above = move_bounds[start_element.state.layer_idx + 1];
            bool root = out.branches.empty();
            for (size_t parent_idx = 0; parent_idx < start_element.parents.size(); ++ parent_idx) {
                Branch branch;
                branch.path.emplace_back(&start_element);
                // Traverse each branch until it branches again.
                SupportElement &first_parent = layer_above[start_element.parents[parent_idx]];
                assert(! first_parent.state.marked);
                assert(branch.path.back()->state.layer_idx + 1 == first_parent.state.layer_idx);
                branch.path.emplace_back(&first_parent);
                if (first_parent.parents.size() < 2)
                    first_parent.state.marked = true;
                SupportElement *next_branch = nullptr;
                if (first_parent.parents.size() == 1) {
                    for (SupportElement *parent = &first_parent;;) {
                        assert(parent->state.marked);
                        SupportElement &next_parent = move_bounds[parent->state.layer_idx + 1][parent->parents.front()];
                        assert(! next_parent.state.marked);
                        assert(branch.path.back()->state.layer_idx + 1 == next_parent.state.layer_idx);
                        branch.path.emplace_back(&next_parent);
                        if (next_parent.parents.size() > 1) {
                            // Branching point was reached.
                            next_branch = &next_parent;
                            break;
                        }
                        next_parent.state.marked = true;
                        if (next_parent.parents.size() == 0)
                            // Tip is reached.
                            break;
                        parent = &next_parent;
                    }
                } else if (first_parent.parents.size() > 1)
                    // Branching point was reached.
                    next_branch = &first_parent;
                assert(branch.path.size() >= 2);
                assert(next_branch == nullptr || ! next_branch->state.marked);
                branch.has_root = root;
                branch.has_tip  = ! next_branch;
                out.branches.emplace_back(std::move(branch));
                if (next_branch)
                    visit_recursive(move_bounds, *next_branch, out);
            }
        }
    };

    for (LayerIndex layer_idx = 0; layer_idx + 1 < LayerIndex(move_bounds.size()); ++ layer_idx) {
//        int ielement;
        for (SupportElement& start_element : move_bounds[layer_idx]) {
            if (!start_element.state.marked && !start_element.parents.empty()) {
#if 0
                int found = 0;
                if (layer_idx > 0) {
                    for (auto& el : move_bounds[layer_idx - 1]) {
                        for (auto iparent : el.parents)
                            if (iparent == ielement)
                                ++found;
                    }
                    if (found != 0)
                        printf("Found: %d\n", found);
                }
#endif
                trees.push_back({});
                TreeVisitor::visit_recursive(move_bounds, start_element, trees.back());
                assert(!trees.back().branches.empty());
                //FIXME debugging
#if 0
                if (start_element.state.lost) {
                }
                else if (start_element.state.verylost) {
                } else
                    trees.pop_back();
#endif
            }
//            ++ ielement;
        }
    }

    const SlicingParameters &slicing_params = print_object.slicing_parameters();
    MeshSlicingParams mesh_slicing_params;
    mesh_slicing_params.mode = MeshSlicingParams::SlicingMode::Positive;

    tbb::parallel_for(tbb::blocked_range<size_t>(0, trees.size(), 1),
        [&trees, &volumes, &config, &slicing_params, &move_bounds, &mesh_slicing_params, &interface_placer, &throw_on_cancel](const tbb::blocked_range<size_t> &range) {
            for (size_t tree_id = range.begin(); tree_id < range.end(); ++ tree_id) {
                Tree &tree = trees[tree_id];
                std::vector<BranchSlices> branch_slices(tree.branches.size());
                // Slice the branches of a tree in parallel, since a few large trees often hold most of them.
                tbb::parallel_for(size_t(0), tree.branches.size(), [&](size_t branch_id) {
                    const Branch            &branch = tree.branches[branch_id];
                    indexed_triangle_set     partial_mesh;
                    std::vector<float>       slice_z;
                    std::vector<Polygons>    bottom_contacts;
                    // Triangulate the tube.
                    std::pair<float, float> zspan = extrude_branch(branch.path, config, slicing_params, move_bounds, branch.has_root, partial_mesh);
                    // The round end of a branch may reach past the layers of the support, where nothing prints. As in
                    // BambuStudio.
                    LayerIndex layer_begin = std::max(LayerIndex(0), branch.has_root ?
                        branch.path.front()->state.layer_idx :
                        std::min(branch.path.front()->state.layer_idx, layer_idx_ceil(slicing_params, config, zspan.first)));
                    LayerIndex layer_end   = std::min(LayerIndex(move_bounds.size()), (branch.has_tip ?
                        branch.path.back()->state.layer_idx :
                        std::max(branch.path.back()->state.layer_idx, layer_idx_floor(slicing_params, config, zspan.second))) + 1);
                    if (layer_begin >= layer_end)
                        return;
                    for (LayerIndex layer_idx = layer_begin; layer_idx < layer_end; ++ layer_idx) {
                        const double print_z  = layer_z(slicing_params, config, layer_idx);
                        const double bottom_z = layer_idx > 0 ? layer_z(slicing_params, config, layer_idx - 1) : 0.;
                        slice_z.emplace_back(float(0.5 * (bottom_z + print_z)));
                    }

                    std::vector<Polygons> slices = slice_mesh(partial_mesh, slice_z, mesh_slicing_params, throw_on_cancel);

                    // ORCA: guard against empty slices from meshing.
                    if (slices.empty())
                        return;

                    // ORCA: trim tiny fragments to reduce degenerate polygon booleans.
                    const double tiny_area = tiny_area_threshold();
                    tbb::parallel_for(LayerIndex(0), LayerIndex(slices.size()), [&](const LayerIndex i) {
                        // ORCA: safety offset when trimming collision/bed to improve robustness.
                        slices[i] = diff_clipped(slices[i], volumes.getCollision(0, layer_begin + i, true), ApplySafetyOffset::Yes); // FIXME parent_uses_min || draw_area.element->state.use_min_xy_dist);
                        slices[i] = intersection(slices[i], volumes.m_bed_area, ApplySafetyOffset::Yes);
                        // Belt floor: clip branch slices against the belt surface plane.
                        LayerIndex belt_idx = layer_begin + i;
                        if (belt_idx < LayerIndex(volumes.m_belt_floor.size()) && !volumes.m_belt_floor[belt_idx].empty())
                            slices[i] = diff(slices[i], volumes.m_belt_floor[belt_idx]);
                        remove_small(slices[i], tiny_area);
                    });

                    size_t num_empty = 0;

                    if (slices.front().empty()) {
                        // Some of the initial layers are empty.
                        num_empty = std::find_if(slices.begin(), slices.end(), [](auto &s) { return !s.empty(); }) - slices.begin();
                    }

                    // ORCA: trim leading empty slices to keep layer indices aligned.
                    if (num_empty >= slices.size())
                        return;

                    if (num_empty > 0) {
                        slices.erase(slices.begin(), slices.begin() + num_empty);
                        layer_begin += LayerIndex(num_empty);
                    }

                    // ORCA: use the trimmed front slice as the contact reference.
                    Polygons slice_front_contact = slices.front();

                    if (branch.has_root) {
                        if (branch.path.front()->state.to_model_gracious) {
                            if (config.settings.support_floor_layers > 0) {
                                // If bottom Z gap is non-zero, keep bottom contacts even when not touching the model.
                                Polygons contacts;

                                // ORCA: non-zero bottom Z should not be clipped by placeable areas.
                                if (config.support_rests_on_model && config.z_distance_bottom_layers > 0 && layer_begin > 0)
                                    contacts = slice_front_contact;
                                else {
                                    Polygons placeable = volumes.getPlaceableAreas(0, layer_begin, [] {});
                                    contacts = intersection_clipped(slice_front_contact, placeable, ApplySafetyOffset::Yes);
                                }

                                remove_small(contacts, tiny_area);

                                // ORCA: ensure bottom contacts exist if clipping removed them.
                                if (contacts.empty() && config.support_rests_on_model && layer_begin > 0 && !slice_front_contact.empty())
                                    contacts = slice_front_contact;
                                if (!contacts.empty())
                                    bottom_contacts.emplace_back(std::move(contacts));
                            }
                        } else if (layer_begin > 0 && (volumes.m_belt_floor.empty() || num_empty == 0)) {
                            // Belt-floor clipping makes initial slices empty often; without this
                            // gate, "verylost" branches propagate rest_support down to layer 0 and
                            // OOM on tall belt prints.
                            // Drop down areas that do rest non - gracefully on the model to ensure the branch actually rests on something.
                            struct BottomExtraSlice {
                                Polygons polygons;
                                double   area;
                            };
                            std::vector<BottomExtraSlice>   bottom_extra_slices;
                            Polygons                        rest_support;
                            coord_t                         bottom_radius = support_element_radius(config, *branch.path.front());
                            // Belt printer (GeneratorOnly belt floor): the tilted belt surface is the
                            // build surface, so a branch should terminate ON the belt with a thin tip,
                            // not stamp its full footprint straight down to Z=0 and weld neighbouring
                            // branches into a solid floor slab. m_belt_floor is only populated in that
                            // mode, so it doubles as the gate (no effect on other printer types).
                            const bool                      belt_mode = !volumes.m_belt_floor.empty();
                            // Don't propagate further than 1.5 * bottom radius.
                            //LayerIndex                      layers_propagate_max = 2 * bottom_radius / config.layer_height;
                            LayerIndex                      layers_propagate_max = 5 * bottom_radius / config.layer_height;
                            LayerIndex                      layer_bottommost = (branch.path.front()->state.verylost && !belt_mode) ?
                                // If the tree bottom is hanging in the air, bring it down to some surface.
                                0 :
                                // In belt mode never force-drop to Z=0 (the belt clip below handles
                                // termination); otherwise the "verylost" branch welds into the slab.
                                //FIXME the "verylost" branches should stop when crossing another support.
                                std::max(0, layer_begin - layers_propagate_max);
                            double                          support_area_min_radius = M_PI * sqr(double(config.branch_radius));
                            double                          support_area_stop = std::max(0.2 * M_PI * sqr(double(bottom_radius)), 0.5 * support_area_min_radius);
                             // Only propagate until the rest area is smaller than this threshold.
                            //double                          support_area_min = 0.1 * support_area_min_radius;
                            for (LayerIndex layer_idx = layer_begin - 1; layer_idx >= layer_bottommost; -- layer_idx) {
                                LayerIndex collision_layer = (layer_idx == layer_begin - 1) ? layer_begin : layer_idx;
                                Polygons collision = volumes.getCollision(0, collision_layer, false);
                                rest_support = diff_clipped(rest_support.empty() ? slice_front_contact : rest_support, collision, ApplySafetyOffset::Yes);
                                // Belt floor: clip propagated support at belt surface.
                                bool belt_cut = false;
                                if (layer_idx < LayerIndex(volumes.m_belt_floor.size()) && !volumes.m_belt_floor[layer_idx].empty()) {
                                    double area_before = area(rest_support);
                                    rest_support = diff(rest_support, volumes.m_belt_floor[layer_idx]);
                                    // The belt counts as "reached" only when it actually removes part
                                    // of this branch's footprint. The belt half-plane is non-empty at
                                    // every near-belt layer, so testing non-emptiness alone would
                                    // terminate a laterally-distant branch ~1 layer above true contact,
                                    // leaving a gap. Require a real area reduction instead.
                                    belt_cut = belt_mode && area(rest_support) < area_before - tiny_area;
                                }
                                remove_small(rest_support, tiny_area);
                                double rest_support_area = area(rest_support);
                                if (rest_support_area < support_area_stop)
                                    // Don't propagate a fraction of the tree contact surface.
                                    break;
                                bottom_extra_slices.push_back({ rest_support, rest_support_area });
                                // Belt mode: once the belt surface actually starts cutting this branch
                                // it has reached the belt — keep this last (belt-clipped) slice as the
                                // contact and stop, rather than stamping the footprint further down.
                                if (belt_cut)
                                    break;
                            }
                            // Now remove those bottom slices that are not supported at all.
#if 0
                            while (! bottom_extra_slices.empty()) {
                                Polygons this_bottom_contacts = intersection_clipped(
                                    bottom_extra_slices.back().polygons, volumes.getPlaceableAreas(0, layer_begin - LayerIndex(bottom_extra_slices.size()), [] {}));
                                if (area(this_bottom_contacts) < support_area_min)
                                    bottom_extra_slices.pop_back();
                                else {
                                    // At least a fraction of the tree bottom is considered to be supported.
                                    if (config.settings.support_floor_layers > 0)
                                        // Turn this fraction of the tree bottom into a contact layer.
                                        bottom_contacts.emplace_back(std::move(this_bottom_contacts));
                                    break;
                                }
                            }
#endif
                            // Belt mode: no solid support-floor pad under these branches — it is what
                            // welds neighbouring belt-terminating branches into the dense Z=0 slab.
                            // They simply taper out onto the tilted belt as distributed thin contacts.
                            if (!belt_mode && config.settings.support_floor_layers > 0) {
                                Polygons contacts;
                                if (!bottom_extra_slices.empty()) {
                                    const int contact_idx = int(bottom_extra_slices.size()) - 1; // Use the lowest contact slice as the footprint.

                                    // ORCA: non-zero bottom Z should not be clipped by placeable areas.
                                    if (config.support_rests_on_model && config.z_distance_bottom_layers > 0 && layer_begin > 0)
                                        contacts = intersection_clipped(bottom_extra_slices[contact_idx].polygons, Polygons{volumes.m_bed_area}, ApplySafetyOffset::Yes);
                                    else {
                                        Polygons placeable = volumes.getPlaceableAreas(0, layer_begin, [] {});
                                        contacts = intersection_clipped(bottom_extra_slices[contact_idx].polygons, placeable, ApplySafetyOffset::Yes);
                                    }
                                } else {
                                    // Fallback: use the current contact slice when no propagation happened.
                                    if (config.support_rests_on_model && config.z_distance_bottom_layers > 0 && layer_begin > 0)
                                        contacts = slice_front_contact;
                                    else {
                                        Polygons placeable = volumes.getPlaceableAreas(0, layer_begin, [] {});
                                        contacts = intersection_clipped(slice_front_contact, placeable, ApplySafetyOffset::Yes);
                                    }
                                }

                                remove_small(contacts, tiny_area);

                                if (!contacts.empty())
                                    bottom_contacts.emplace_back(std::move(contacts));

                                // ORCA: ensure bottom contacts exist if clipping removed them.
                                if (bottom_contacts.empty() && config.support_rests_on_model && layer_begin > 0 && !slice_front_contact.empty())
                                    bottom_contacts.emplace_back(slice_front_contact);
                            }
                            layer_begin -= LayerIndex(bottom_extra_slices.size());
                            slices.insert(slices.begin(), bottom_extra_slices.size(), {});
                            auto it_dst = slices.begin();
                            for (auto it_src = bottom_extra_slices.rbegin(); it_src != bottom_extra_slices.rend(); ++ it_src)
                                *it_dst ++ = std::move(it_src->polygons);
                        }

                        // ORCA: retain bottom contacts even when no placeable areas intersect.
                        // Skipped in belt mode (m_belt_floor populated) so we don't re-introduce a
                        // solid floor pad for branches that terminate on the tilted belt surface.
                        if (volumes.m_belt_floor.empty() &&
                            branch.has_root && config.support_rests_on_model && branch.path.front()->state.layer_idx > 0 &&
                            config.settings.support_floor_layers > 0 && config.z_distance_bottom_layers > 0 &&
                            bottom_contacts.empty() && !slice_front_contact.empty())
                            bottom_contacts.emplace_back(slice_front_contact);

                    }
                    // ORCA: bottom contacts provide the footprint; interface layers are built later.
                    branch_slices[branch_id] = { layer_begin, std::move(slices), std::move(bottom_contacts) };
                }, tbb::simple_partitioner());

                for (size_t branch_id = 0; branch_id < tree.branches.size(); ++ branch_id) {
                    auto &[layer_begin, slices, bottom_contacts] = branch_slices[branch_id];
                    if (slices.empty())
                        continue;

                    recover_pending_branch_roofs(interface_placer, tree.branches[branch_id].path, layer_begin, slices);

                    while (! slices.empty() && slices.back().empty()) {
                        slices.pop_back();
                    }

                    // ORCA: compute layer_end after trimming trailing empty slices.
                    const LayerIndex layer_end = layer_begin + LayerIndex(slices.size());

                    if (layer_begin < layer_end) {
                        LayerIndex new_begin = tree.first_layer_id == -1 ? layer_begin : std::min(tree.first_layer_id, layer_begin);
                        LayerIndex new_end   = tree.first_layer_id == -1 ? layer_end : std::max(tree.first_layer_id + LayerIndex(tree.slices.size()), layer_end);
                        size_t     new_size  = size_t(new_end - new_begin);
                        if (tree.first_layer_id == -1) {
                        } else if (tree.slices.capacity() < new_size) {
                            std::vector<Slice> new_slices;
                            new_slices.reserve(new_size);
                            if (LayerIndex dif = tree.first_layer_id - new_begin; dif > 0)
                                new_slices.insert(new_slices.end(), dif, {});
                            append(new_slices, std::move(tree.slices));
                            tree.slices.swap(new_slices);
                        } else if (LayerIndex dif = tree.first_layer_id - new_begin; dif > 0)
                            tree.slices.insert(tree.slices.begin(), tree.first_layer_id - new_begin, {});
                        tree.slices.insert(tree.slices.end(), new_size - tree.slices.size(), {});
                        for (LayerIndex i = layer_begin; i != layer_end; ++ i) {
                            int j = i - layer_begin;
                            Polygons &src = slices[j];
                            bool has_bottom_contacts = j < int(bottom_contacts.size()) && !bottom_contacts[j].empty();

                            // ORCA: preserve bottom contacts even if base polygons are empty.
                            if (!src.empty() || has_bottom_contacts) {
                                Slice &dst = tree.slices[i - new_begin];
                                if (++ dst.num_branches > 1) {
                                    if (!src.empty())
                                        append(dst.polygons, std::move(src));
                                    if (has_bottom_contacts)
                                        append(dst.bottom_contacts, std::move(bottom_contacts[j]));
                                } else {
                                    if (!src.empty())
                                        dst.polygons = std::move(src);
                                    if (has_bottom_contacts)
                                        dst.bottom_contacts = std::move(bottom_contacts[j]);
                                }
                            }
                        }

                        tree.first_layer_id = new_begin;
                    }
                }
            }
        }, tbb::simple_partitioner());

    tbb::parallel_for(tbb::blocked_range<size_t>(0, trees.size(), 1),
        [&trees, &throw_on_cancel](const tbb::blocked_range<size_t> &range) {
        for (size_t tree_id = range.begin(); tree_id < range.end(); ++ tree_id) {
            Tree &tree = trees[tree_id];
            tbb::parallel_for(size_t(0), tree.slices.size(), [&tree](size_t slice_id) {
                Slice &slice = tree.slices[slice_id];
                if (slice.num_branches > 1) {
                    // ORCA: avoid union_ on empty containers.
                    if (!slice.polygons.empty())
                        slice.polygons = union_(slice.polygons);
                    if (!slice.bottom_contacts.empty())
                        slice.bottom_contacts = union_(slice.bottom_contacts);

                    slice.num_branches = 1;
                }
            });

            throw_on_cancel();
        }
    }, tbb::simple_partitioner());

    size_t num_layers = 0;
    for (Tree &tree : trees)
        if (tree.first_layer_id >= 0)
            num_layers = std::max(num_layers, size_t(tree.first_layer_id + tree.slices.size()));

    std::vector<Slice> slices(num_layers, Slice{});
    for (Tree &tree : trees)
        if (tree.first_layer_id >= 0) {
            for (LayerIndex i = tree.first_layer_id; i != tree.first_layer_id + LayerIndex(tree.slices.size()); ++ i) {
                Slice &src = tree.slices[i - tree.first_layer_id];
                bool has_bottom_contacts = !src.bottom_contacts.empty();

                // ORCA: preserve bottom contacts even if base polygons are empty.
                if (!src.polygons.empty() || has_bottom_contacts) {
                    Slice &dst = slices[i];

                    if (++ dst.num_branches > 1) {
                        if (!src.polygons.empty())
                            append(dst.polygons, std::move(src.polygons));
                        if (has_bottom_contacts)
                            append(dst.bottom_contacts, std::move(src.bottom_contacts));
                    } else {
                        if (!src.polygons.empty())
                            dst.polygons = std::move(src.polygons);
                        if (has_bottom_contacts)
                            dst.bottom_contacts = std::move(src.bottom_contacts);
                    }
                }
            }
        }

    tbb::parallel_for(tbb::blocked_range<size_t>(0, std::min(move_bounds.size(), slices.size()), 1),
        [&volumes, &print_object, &config, &slices, &bottom_contacts, &top_contacts, &intermediate_layers, &layer_storage, &throw_on_cancel](const tbb::blocked_range<size_t> &range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx) {
            Slice &slice = slices[layer_idx];
            assert(intermediate_layers[layer_idx] == nullptr);
            // ORCA: avoid union_ on empty inputs.
            Polygons base_layer_polygons     = slice.polygons.empty() ? Polygons{} :
                (slice.num_branches > 1 ? union_(slice.polygons) : std::move(slice.polygons));
            Polygons bottom_contact_polygons = slice.bottom_contacts.empty() ? Polygons{} :
                (slice.num_branches > 1 ? union_(slice.bottom_contacts) : std::move(slice.bottom_contacts));

            if (! base_layer_polygons.empty()) {
                // Most of the time in this function is this union call. Can take 300+ ms when a lot of areas are to be unioned.
                base_layer_polygons = smooth_outward(union_(base_layer_polygons), config.support_line_width); //FIXME was .smooth(50);
                //smooth_outward(closing(std::move(bottom), closing_distance + minimum_island_radius, closing_distance, SUPPORT_SURFACES_OFFSET_PARAMETERS), smoothing_distance) :
                // simplify a bit, to ensure the output does not contain outrageous amounts of vertices. Should not be necessary, just a precaution.
                base_layer_polygons = polygons_simplify(base_layer_polygons, std::min(scaled<double>(0.03), double(config.resolution)));
                // Outward smoothing must preserve the feasible domain used for
                // the branch slices, including model, bed and belt constraints.
                base_layer_polygons = diff_clipped(base_layer_polygons, volumes.getCollision(0, layer_idx, true), ApplySafetyOffset::Yes);
                base_layer_polygons = intersection_clipped(base_layer_polygons, Polygons{volumes.m_bed_area}, ApplySafetyOffset::Yes);
                if (layer_idx < volumes.m_belt_floor.size() && !volumes.m_belt_floor[layer_idx].empty())
                    base_layer_polygons = diff(base_layer_polygons, volumes.m_belt_floor[layer_idx]);
            }

            // Keep the branch body intact until its shell paths are offset.
            // Interface ownership is applied in generate_support_toolpaths().
            SupportGeneratorLayer *top_contact_layer = top_contacts.empty() ? nullptr : top_contacts[layer_idx];
            if (top_contact_layer && ! top_contact_layer->polygons.empty() && ! base_layer_polygons.empty()) {
                if (! bottom_contact_polygons.empty())
                    //FIXME it may be better to clip bottom contacts with top contacts first after they are propagated to produce interface layers.
                    bottom_contact_polygons = diff(bottom_contact_polygons, top_contact_layer->polygons);
            }
            if (! bottom_contact_polygons.empty()) {
                base_layer_polygons = diff(base_layer_polygons, bottom_contact_polygons);
                SupportGeneratorLayer *bottom_contact_layer = bottom_contacts[layer_idx] = &layer_allocate(
                    layer_storage, SupporLayerType::BottomContact, print_object.slicing_parameters(), config, layer_idx);
                bottom_contact_layer->polygons = std::move(bottom_contact_polygons);
            }
            if (! base_layer_polygons.empty()) {
                SupportGeneratorLayer *base_layer = intermediate_layers[layer_idx] = &layer_allocate(
                    layer_storage, SupporLayerType::Base, print_object.slicing_parameters(), config, layer_idx);
                base_layer->polygons = union_(base_layer_polygons);
            }

            throw_on_cancel();
        }
    }, tbb::simple_partitioner());
}

} // namespace TreeSupport3D

void generate_tree_support_3D(PrintObject &print_object, TreeSupport* tree_support, std::function<void()> throw_on_cancel)
{
    size_t idx = 0;
    for (const PrintObject *po : print_object.print()->objects()) {
        if (po == &print_object)
            break;
        ++idx;
    }

    Points bedpts = tree_support->m_machine_border.contour.points;
    Pointfs bedptsf;
    std::transform(bedpts.begin(), bedpts.end(), std::back_inserter(bedptsf), [](const Point &p) { return unscale(p); });
    BuildVolume build_volume{ bedptsf, tree_support->m_print_config->printable_height, {}, {} };

    TreeSupport3D::generate_support_areas(*print_object.print(), tree_support, build_volume, { idx }, throw_on_cancel);
}

} // namespace Slic3r
