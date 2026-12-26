#include "AdaptiveLayerMerge.hpp"
#include "ExPolygon.hpp"
#include "AdaptiveLayerMerge.hpp"
#include "ExtrusionEntity.hpp"
#include "Config.hpp"
#include "Exception.hpp"
#include "AdaptiveLayerMerge.hpp"
#include "Line.hpp"
#include "Flow.hpp"
#include "Model.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "Polyline.hpp"
#include "Print.hpp"
#include "BeltTransform.hpp"

#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "ConnectedBodies.hpp"
#include "Geometry.hpp"
#include "I18N.hpp"
#include "Layer.hpp"
#include "MutablePolygon.hpp"
#include "PerimeterGenerator.hpp"
#include "PrintBase.hpp"
#include "PrintConfig.hpp"
#include "SLA/IndexedMesh.hpp"
#include "Support/SupportMaterial.hpp"
#include "Support/SupportCommon.hpp"
#include "Support/SupportSpotsGenerator.hpp"
#include "Support/TreeSupport.hpp"
#include "Support/TreeSupportMD.hpp"
#include "Surface.hpp"
#include "Slicing.hpp"
#include "Tesselate.hpp"
#include "TriangleMeshSlicer.hpp"
#include "Utils.hpp"
#include "Fill/FillAdaptive.hpp"
#include "Fill/Fill.hpp"
#include "Fill/FillLightning.hpp"
#include "Fill/AdaptiveInfillField.hpp"
#include "format.hpp"
#include "AABBTreeIndirect.hpp"
#include "AABBTreeLines.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <cmath>
#include <chrono>
#include <Shiny/ShinyMacros.h>
#include <boost/date_time/posix_time/ptime.hpp>
#include <boost/date_time/posix_time/posix_time_types.hpp>
#include <array>
#include <cstddef>
#include <cstdlib>
#include <cstdint>
#include <float.h>
#include <array>
#include <functional>
#include <ios>
#include <iomanip>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <limits>
#include <map>
#include <math.h>
#include <mutex>
#include <set>
#include <optional>
#include <ratio>
#include <string>
#include <oneapi/tbb/blocked_range.h>
#include <oneapi/tbb/concurrent_vector.h>
#include <oneapi/tbb/parallel_for.h>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include <boost/log/trivial.hpp>
#include <Eigen/Core>

#include <tbb/parallel_for.h>
#include <tbb/parallel_invoke.h>
#include <tbb/spin_mutex.h>
#include <tbb/concurrent_unordered_set.h>

#include <Shiny/Shiny.h>
#include <vector>
#include <tbb/concurrent_unordered_map.h>
#include "ExtrusionEntityCollection.hpp"
#include "Fill/FillBase.hpp"
#include "Fill/Lightning/Generator.hpp"
#include "SurfaceCollection.hpp"
#include "TriangleMesh.hpp"
#include "BeltBrim.hpp"

namespace Slic3r { enum class EnforcerBlockerType : int8_t; }

using namespace std::literals;

//! macro used to mark string used at localization,
//! return same string
#define L(s) Slic3r::I18N::translate(s)

// #define PRINT_OBJECT_TIMING

#ifdef PRINT_OBJECT_TIMING
    // time limit for one Clipper operation (union / diff / offset), in ms
    #define PRINT_OBJECT_TIME_LIMIT_DEFAULT 50
    #include <boost/current_function.hpp>
    #include "Timer.hpp"
    #define PRINT_OBJECT_TIME_LIMIT_SECONDS(limit) Timing::TimeLimitAlarm time_limit_alarm(uint64_t(limit) * 1000000000l, BOOST_CURRENT_FUNCTION)
    #define PRINT_OBJECT_TIME_LIMIT_MILLIS(limit) Timing::TimeLimitAlarm time_limit_alarm(uint64_t(limit) * 1000000l, BOOST_CURRENT_FUNCTION)
#else
    #define PRINT_OBJECT_TIME_LIMIT_SECONDS(limit) do {} while(false)
    #define PRINT_OBJECT_TIME_LIMIT_MILLIS(limit) do {} while(false)
#endif // PRINT_OBJECT_TIMING

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
#define SLIC3R_DEBUG
#endif

// #define SLIC3R_DEBUG
// Make assert active if SLIC3R_DEBUG
#ifdef SLIC3R_DEBUG
    #undef NDEBUG
    #define DEBUG
    #define _DEBUG
    #include "SVG.hpp"
    #undef assert
    #include <cassert>
#endif

namespace Slic3r {

// Constructor is called from the main thread, therefore all Model / ModelObject / ModelIntance data are valid.
PrintObject::PrintObject(Print* print, ModelObject* model_object, const Transform3d& trafo, PrintInstances&& instances) :
    PrintObjectBaseWithState(print, model_object),
    m_trafo(trafo),
    // BBS
    m_tree_support_preview_cache(nullptr)
{
    // Compute centering offet to be applied to our meshes so that we work with smaller coordinates
    // requiring less bits to represent Clipper coordinates.

	// Snug bounding box of a rotated and scaled object by the 1st instantion, without the instance translation applied.
	// All the instances share the transformation matrix with the exception of translation in XY and rotation by Z,
	// therefore a bounding box from 1st instance of a ModelObject is good enough for calculating the object center,
	// snug height and an approximate bounding box in XY.
    BoundingBoxf3  bbox        = model_object->raw_bounding_box();
    Vec3d 		   bbox_center = bbox.center();

	// We may need to rotate the bbox / bbox_center from the original instance to the current instance.
	double z_diff = Geometry::rotation_diff_z(model_object->instances.front()->get_rotation(), instances.front().model_instance->get_rotation());
	if (std::abs(z_diff) > EPSILON) {
		auto z_rot  = Eigen::AngleAxisd(z_diff, Vec3d::UnitZ());
		bbox 		= bbox.transformed(Transform3d(z_rot));
		bbox_center = (z_rot * bbox_center).eval();
	}

    // Center of the transformed mesh (without translation).
    m_center_offset = Point::new_scale(bbox_center.x(), bbox_center.y());
    // Size of the transformed mesh. This bounding may not be snug in XY plane, but it is snug in Z.
    m_size = (bbox.size() * (1. / SCALING_FACTOR)).cast<coord_t>();
    m_max_z = scaled(model_object->instance_bounding_box(0).max(2));

    this->set_instances(std::move(instances));
}

PrintObject::~PrintObject()
{
    BOOST_LOG_TRIVIAL(info) << __FUNCTION__ << boost::format(": this=%1%, m_shared_object %2%")%this%m_shared_object;
    if (m_shared_regions && -- m_shared_regions->m_ref_cnt == 0) delete m_shared_regions;
    clear_layers();
    clear_support_layers();
}

PrintBase::ApplyStatus PrintObject::set_instances(PrintInstances &&instances)
{
    for (PrintInstance &i : instances)
    	// Add the center offset, which will be subtracted from the mesh when slicing.
    	i.shift += m_center_offset;
    // Invalidate and set copies.
    PrintBase::ApplyStatus status = PrintBase::APPLY_STATUS_UNCHANGED;
    bool equal_length = instances.size() == m_instances.size();
    bool equal = equal_length && std::equal(instances.begin(), instances.end(), m_instances.begin(),
    	[](const PrintInstance& lhs, const PrintInstance& rhs) { return lhs.model_instance == rhs.model_instance && lhs.shift == rhs.shift; });
    if (! equal) {
        status = PrintBase::APPLY_STATUS_CHANGED;
        // Tree supports stay inside the bed shape at the first instance, and all supports avoid the bed exclusion volumes at every instance.
        const bool first_moved = instances.empty() || m_instances.empty() || instances.front().shift != m_instances.front().shift;
        const bool support_follows_instances = this->has_support_material() &&
            ((is_tree(m_config.support_type.value) && first_moved) || has_bed_exclude_volumes(m_print->config()));
        if ((support_follows_instances && this->invalidate_step(posSupportMaterial)) ||
            m_print->invalidate_steps({ psSkirtBrim, psGCodeExport }) ||
            (! equal_length && m_print->invalidate_step(psWipeTower)))
            status = PrintBase::APPLY_STATUS_INVALIDATED;
        m_instances = std::move(instances);
	    for (PrintInstance &i : m_instances)
	    	i.print_object = this;
    }
    return status;
}

std::vector<std::reference_wrapper<const PrintRegion>> PrintObject::all_regions() const
{
    std::vector<std::reference_wrapper<const PrintRegion>> out;
    if(!m_shared_regions)
        return out;
        
    out.reserve(m_shared_regions->all_regions.size());
    for (const std::unique_ptr<Slic3r::PrintRegion> &region : m_shared_regions->all_regions)
        out.emplace_back(*region.get());
    return out;
}

Polygons create_polyholes(const Point center, const coord_t radius, const coord_t nozzle_diameter, bool multiple, int max_edges)
{
    // n = max(round(2 * d), 3); // for 0.4mm nozzle
    size_t nb_edges = (int)std::min(max_edges, std::max(3, (int)std::round(4.0 * unscaled(radius) * 0.4 / unscaled(nozzle_diameter))));
    // cylinder(h = h, r = d / cos (180 / n), $fn = n);
    //create x polyholes by rotation if multiple
    int nb_polyhole = 1;
    float rotation = 0;
    if (multiple) {
        nb_polyhole = 5;
        rotation = 2 * float(PI) / (nb_edges * nb_polyhole);
    }
    Polygons list;
    for (int i_poly = 0; i_poly < nb_polyhole; i_poly++)
        list.emplace_back();
    for (int i_poly = 0; i_poly < nb_polyhole; i_poly++) {
        Polygon& pts = (((i_poly % 2) == 0) ? list[i_poly / 2] : list[(nb_polyhole + 1) / 2 + i_poly / 2]);
        const float new_radius = radius / float(std::cos(PI / nb_edges));
        for (size_t i_edge = 0; i_edge < nb_edges; ++i_edge) {
            float angle = rotation * i_poly + (float(PI) * 2 * (float)i_edge) / nb_edges;
            pts.points.emplace_back(center.x() + new_radius * cos(angle), center.y() + new_radius * sin(angle));
        }
        pts.make_clockwise();
    }
    //alternate
    return list;
}

// Detect and convert holes to polyholes, implementation is ported from SuperSlicer
void PrintObject::_transform_hole_to_polyholes()
{
    // get all circular holes for each layer
    // the id is center-diameter-extruderid
    //the tuple is Point center; float diameter_max; int extruder_id; coord_t max_variation; bool twist; int max_edges;
    std::vector<std::vector<std::pair<std::tuple<Point, float, int, coord_t, bool, int>, Polygon*>>> layerid2center;
    for (size_t i = 0; i < this->m_layers.size(); i++) layerid2center.emplace_back();
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, m_layers.size()),
        [this, &layerid2center](const tbb::blocked_range<size_t>& range) {
        for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx) {
            m_print->throw_if_canceled();
            Layer* layer = m_layers[layer_idx];
            for (size_t region_idx = 0; region_idx < layer->m_regions.size(); ++region_idx)
            {
                if (layer->m_regions[region_idx]->region().config().hole_to_polyhole) {
                    for (Surface& surf : layer->m_regions[region_idx]->slices.surfaces) {
                        for (Polygon& hole : surf.expolygon.holes) {
                            //test if convex (as it's clockwise bc it's a hole, we have to do the opposite)
                            if (hole.convex_points(PI).empty() && hole.points.size() > 8) {
                                // Computing circle center
                                Point center = hole.centroid();
                                double diameter_min = std::numeric_limits<float>::max(), diameter_max = 0;
                                double diameter_sum = 0;
                                for (int i = 0; i < hole.points.size(); ++i) {
                                    double dist = hole.points[i].distance_to(center);
                                    diameter_min = std::min(diameter_min, dist);
                                    diameter_max = std::max(diameter_max, dist);
                                    diameter_sum += dist;
                                }
                                //also use center of lines to check it's not a rectangle
                                double diameter_line_min = std::numeric_limits<float>::max(), diameter_line_max = 0;
                                Lines hole_lines = hole.lines();
                                for (Line l : hole_lines) {
                                    Point midline = (l.a + l.b) / 2;
                                    double dist = center.distance_to(midline);
                                    diameter_line_min = std::min(diameter_line_min, dist);
                                    diameter_line_max = std::max(diameter_line_max, dist);
                                }


                                // SCALED_EPSILON was a bit too harsh. Now using a config, as some may want some harsh setting and some don't.
                                coord_t max_variation = std::max(SCALED_EPSILON, scale_(this->m_layers[layer_idx]->m_regions[region_idx]->region().config().hole_to_polyhole_threshold.get_abs_value(unscaled(diameter_sum / hole.points.size()))));
                                bool twist = this->m_layers[layer_idx]->m_regions[region_idx]->region().config().hole_to_polyhole_twisted.value;
                                int max_edges = this->m_layers[layer_idx]->m_regions[region_idx]->region().config().hole_to_polyhole_max_edges.value;
                                if (diameter_max - diameter_min < max_variation * 2 && diameter_line_max - diameter_line_min < max_variation * 2) {
                                    layerid2center[layer_idx].emplace_back(
                                        std::tuple<Point, float, int, coord_t, bool, int>{center, diameter_max, layer->m_regions[region_idx]->region().config().outer_wall_filament_id.value, max_variation, twist, max_edges}, & hole);
                                }
                            }
                        }
                    }
                }
            }
            // for layer->slices, it will be also replaced later.
        }
    });
    //sort holes per center-diameter
    std::map<std::tuple<Point, float, int, coord_t, bool, int>, std::vector<std::pair<Polygon*, int>>> id2layerz2hole;

    //search & find hole that span at least X layers
    const size_t min_nb_layers = 2;
    for (size_t layer_idx = 0; layer_idx < this->m_layers.size(); ++layer_idx) {
        for (size_t hole_idx = 0; hole_idx < layerid2center[layer_idx].size(); ++hole_idx) {
            //get all other same polygons
            std::tuple<Point, float, int, coord_t, bool, int>& id = layerid2center[layer_idx][hole_idx].first;
            float max_z = layers()[layer_idx]->print_z;
            std::vector<std::pair<Polygon*, int>> holes;
            holes.emplace_back(layerid2center[layer_idx][hole_idx].second, layer_idx);
            for (size_t search_layer_idx = layer_idx + 1; search_layer_idx < this->m_layers.size(); ++search_layer_idx) {
                if (layers()[search_layer_idx]->print_z - layers()[search_layer_idx]->height - max_z > EPSILON) break;
                //search an other polygon with same id
                for (size_t search_hole_idx = 0; search_hole_idx < layerid2center[search_layer_idx].size(); ++search_hole_idx) {
                    std::tuple<Point, float, int, coord_t, bool, int>& search_id = layerid2center[search_layer_idx][search_hole_idx].first;
                    if (std::get<2>(id) == std::get<2>(search_id)
                        && std::get<0>(id).distance_to(std::get<0>(search_id)) < std::get<3>(id)
                        && std::abs(std::get<1>(id) - std::get<1>(search_id)) < std::get<3>(id)
                        ) {
                        max_z = layers()[search_layer_idx]->print_z;
                        holes.emplace_back(layerid2center[search_layer_idx][search_hole_idx].second, search_layer_idx);
                        layerid2center[search_layer_idx].erase(layerid2center[search_layer_idx].begin() + search_hole_idx);
                        search_hole_idx--;
                        break;
                    }
                }
            }
            //check if strait hole or first layer hole (cause of first layer compensation)
            if (holes.size() >= min_nb_layers || (holes.size() == 1 && holes[0].second == 0)) {
                id2layerz2hole.emplace(std::move(id), std::move(holes));
            }
        }
    }
    //create a polyhole per id and replace holes points by it.
    for (auto entry : id2layerz2hole) {
        Polygons polyholes = create_polyholes(std::get<0>(entry.first), std::get<1>(entry.first), scale_(nozzle_diameter_for_filament(print()->config(), int(std::get<2>(entry.first)), print()->is_BBL_printer())), std::get<4>(entry.first), std::get<5>(entry.first));
        for (auto& poly_to_replace : entry.second) {
            Polygon polyhole = polyholes[poly_to_replace.second % polyholes.size()];
            //search the clone in layers->slices
            for (ExPolygon& explo_slice : m_layers[poly_to_replace.second]->lslices) {
                for (Polygon& poly_slice : explo_slice.holes) {
                    if (poly_slice.points == poly_to_replace.first->points) {
                        poly_slice.points = polyhole.points;
                    }
                }
            }
            // copy
            poly_to_replace.first->points = polyhole.points;
        }
    }
}

std::vector<std::set<int>> PrintObject::detect_extruder_geometric_unprintables() const
{
    int extruder_size = m_print->config().nozzle_diameter.size();
    if(extruder_size == 1)
        return std::vector<std::set<int>>(1, std::set<int>());

    std::vector<std::set<int>> geometric_unprintables(extruder_size); // the container to return

    std::vector<std::vector<BedExcludeRegion>> exclusion_regions = get_bed_excluded_regions_by_extruder(m_print->config());
    exclusion_regions.resize(extruder_size);
    const Point plate_origin(scale_(m_print->get_plate_origin().x()), scale_(m_print->get_plate_origin().y()));
    for (std::vector<BedExcludeRegion> &regions : exclusion_regions)
        for (BedExcludeRegion &region : regions)
            region.polygon.translate(plate_origin);

    const std::vector<unsigned int> used_filaments = printing_extruders();
    for (size_t extruder_id = 0; extruder_id < exclusion_regions.size(); ++extruder_id) {
        const bool collision = std::any_of(m_instances.begin(), m_instances.end(), [&](const PrintInstance &instance) {
            return instance.model_instance != nullptr &&
                instance.model_instance->intersects_bed_exclude_regions(exclusion_regions[extruder_id]);
        });
        if (collision)
            geometric_unprintables[extruder_id].insert(used_filaments.begin(), used_filaments.end());
    }

    std::vector<double> printable_height_per_extruder = m_print->config().extruder_printable_height.values;
    assert(printable_height_per_extruder.size() == extruder_size);

    // check unprintable filaments caused by printable height limit
    for (size_t extruder_id = 0; extruder_id < printable_height_per_extruder.size(); ++extruder_id) {
        double printable_height = printable_height_per_extruder[extruder_id];
        for (size_t layer_idx = 0; layer_idx < m_layers.size(); ++layer_idx) {
            auto layer = m_layers[layer_idx];
            if (layer->print_z <= printable_height)
                continue;
            for (auto layerm : layer->regions()) {
                auto region = layerm->region();
                int outer_wall_filament_id = region.config().outer_wall_filament_id;
                int inner_wall_filament_id = region.config().inner_wall_filament_id;
                int internal_solid_filament_id = region.config().internal_solid_filament_id;
                int top_surface_filament_id = region.config().top_surface_filament_id;
                int bottom_surface_filament_id = region.config().bottom_surface_filament_id;
                int sparse_infill_filament_id = region.config().sparse_infill_filament_id;

                if (!layerm->fills.entities.empty()) {
                    if (internal_solid_filament_id > 0)
                        geometric_unprintables[extruder_id].insert(internal_solid_filament_id - 1);
                    if (top_surface_filament_id > 0)
                        geometric_unprintables[extruder_id].insert(top_surface_filament_id - 1);
                    if (bottom_surface_filament_id > 0)
                        geometric_unprintables[extruder_id].insert(bottom_surface_filament_id - 1);
                    if (sparse_infill_filament_id > 0)
                        geometric_unprintables[extruder_id].insert(sparse_infill_filament_id - 1);
                }
                if (!layerm->perimeters.entities.empty()) {
                    if (outer_wall_filament_id > 0)
                        geometric_unprintables[extruder_id].insert(outer_wall_filament_id - 1);
                    if (inner_wall_filament_id > 0)
                        geometric_unprintables[extruder_id].insert(inner_wall_filament_id - 1);
                }
            }
        }
    }

    std::vector<tbb::concurrent_unordered_set<int>> tbb_geometric_unprintables(extruder_size); // the container used in tbb

    std::vector<Polygons> unprintable_area_in_obj_coord =  m_print->get_extruder_unprintable_polygons();
    std::vector<BoundingBox> unprintable_area_bbox;

    // transform the unprintable areas to obj coord is cheaper than thransform obj into world coord
    for (auto& polys : unprintable_area_in_obj_coord) {
        for (auto& poly : polys) {
            poly.translate(-m_instances.front().shift_without_plate_offset());
        }
        unprintable_area_bbox.emplace_back(get_extents(polys));
    }

    // check unprintbale filaments caused by printable area limit
    tbb::parallel_for(tbb::blocked_range<int>(0, m_layers.size()),
        [this, &tbb_geometric_unprintables, &unprintable_area_in_obj_coord, &unprintable_area_bbox](const tbb::blocked_range<int>& range) {
            for (int j = range.begin(); j < range.end(); ++j) {
                auto layer = m_layers[j];
                for (auto layerm : layer->regions()) {
                    const auto& region = layerm->region();
                    int outer_wall_filament_id = region.config().outer_wall_filament_id;
                    int inner_wall_filament_id = region.config().inner_wall_filament_id;
                    int internal_solid_filament_id = region.config().internal_solid_filament_id;
                    int top_surface_filament_id = region.config().top_surface_filament_id;
                    int bottom_surface_filament_id = region.config().bottom_surface_filament_id;
                    int sparse_infill_filament_id = region.config().sparse_infill_filament_id;
                    std::optional<ExPolygons> fill_expolys;
                    BoundingBox fill_bbox;
                    std::optional<ExPolygons> wall_expolys;
                    BoundingBox wall_bbox;

                    for (size_t idx = 0; idx < unprintable_area_in_obj_coord.size(); ++idx) {
                        bool do_infill_filament_detect = (internal_solid_filament_id > 0 && tbb_geometric_unprintables[idx].count(internal_solid_filament_id - 1) == 0) ||
                            (top_surface_filament_id > 0 && tbb_geometric_unprintables[idx].count(top_surface_filament_id - 1) == 0) ||
                            (bottom_surface_filament_id > 0 && tbb_geometric_unprintables[idx].count(bottom_surface_filament_id - 1) == 0) ||
                            (sparse_infill_filament_id > 0 && tbb_geometric_unprintables[idx].count(sparse_infill_filament_id-1) == 0);

                        bool infill_unprintable = !layerm->fills.entities.empty() &&
                            ((internal_solid_filament_id > 0 && tbb_geometric_unprintables[idx].count(internal_solid_filament_id - 1) > 0) ||
                                (top_surface_filament_id > 0 && tbb_geometric_unprintables[idx].count(top_surface_filament_id - 1) > 0) ||
                                (bottom_surface_filament_id > 0 && tbb_geometric_unprintables[idx].count(bottom_surface_filament_id - 1) > 0) ||
                                (sparse_infill_filament_id > 0 && tbb_geometric_unprintables[idx].count(sparse_infill_filament_id - 1) > 0));

                        if (!layerm->fills.entities.empty() && do_infill_filament_detect) {
                            if (!fill_expolys) {
                                fill_expolys = layerm->fill_expolygons;
                                fill_bbox = get_extents(*fill_expolys);
                            }
                            if (fill_bbox.overlap(unprintable_area_bbox[idx]) &&
                                !intersection(*fill_expolys, unprintable_area_in_obj_coord[idx]).empty()) {
                                if (internal_solid_filament_id > 0)
                                    tbb_geometric_unprintables[idx].insert(internal_solid_filament_id - 1);
                                if (top_surface_filament_id > 0)
                                    tbb_geometric_unprintables[idx].insert(top_surface_filament_id - 1);
                                if (bottom_surface_filament_id > 0)
                                    tbb_geometric_unprintables[idx].insert(bottom_surface_filament_id - 1);
                                if (sparse_infill_filament_id > 0)
                                    tbb_geometric_unprintables[idx].insert(sparse_infill_filament_id - 1);
                                infill_unprintable = true;
                            }
                        }

                        bool do_outer_wall_filament_detect = outer_wall_filament_id > 0 && tbb_geometric_unprintables[idx].count(outer_wall_filament_id - 1) == 0;
                        bool do_inner_wall_filament_detect = inner_wall_filament_id > 0 && tbb_geometric_unprintables[idx].count(inner_wall_filament_id - 1) == 0;
                        if (!layerm->perimeters.entities.empty() && (do_outer_wall_filament_detect || do_inner_wall_filament_detect)) {
                            // if infill is unprintable, no need to check wall since wall contour surrounds infill contour
                            if (infill_unprintable) {
                                if (outer_wall_filament_id > 0)
                                    tbb_geometric_unprintables[idx].insert(outer_wall_filament_id - 1);
                                if (inner_wall_filament_id > 0)
                                    tbb_geometric_unprintables[idx].insert(inner_wall_filament_id - 1);
                                continue;
                            }

                            if (!wall_expolys) {
                                if (!fill_expolys) {
                                    fill_expolys = layerm->fill_expolygons;
                                    fill_bbox = get_extents(*fill_expolys);
                                }
                                wall_expolys = diff_ex(layerm->raw_slices, *fill_expolys);
                                wall_bbox = get_extents(*wall_expolys);
                            }

                            if (wall_bbox.overlap(unprintable_area_bbox[idx]) &&
                                !intersection(*wall_expolys, unprintable_area_in_obj_coord[idx]).empty()) {
                                if (outer_wall_filament_id > 0)
                                    tbb_geometric_unprintables[idx].insert(outer_wall_filament_id - 1);
                                if (inner_wall_filament_id > 0)
                                    tbb_geometric_unprintables[idx].insert(inner_wall_filament_id - 1);
                            }
                        }
                    }
                }
            }
        });

    // add the elems in tbb container to final contianer
    for (size_t idx = 0; idx < extruder_size; ++idx) {
        geometric_unprintables[idx].insert(tbb_geometric_unprintables[idx].begin(), tbb_geometric_unprintables[idx].end());
    }

    return geometric_unprintables;
}

// Orca: See Layer::anchor_bridges_in_neighbours(). Applied to the untyped slices restored from the raw slices, so that
// the anchors follow the current wall widths. A layer only reads the lslices of the layers next to it, which this does
// not change.
template<typename ThrowOnCancel>
static void anchor_bridges_in_neighbours(const LayerPtrs &layers, ThrowOnCancel throw_on_cancel)
{
    tbb::parallel_for(tbb::blocked_range<size_t>(0, layers.size()),
        [&layers, &throw_on_cancel](const tbb::blocked_range<size_t> &range) {
            for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
                throw_on_cancel();
                layers[layer_idx]->anchor_bridges_in_neighbours();
            }
        });
    throw_on_cancel();
}

// 1) Merges typed region slices into stInternal type.
// 2) Increases an "extra perimeters" counter at region slices where needed.
// 3) Generates perimeters, gap fills and fill regions (fill regions of type stInternal).
void PrintObject::make_perimeters()
{
    // prerequisites
    this->slice();

    if (! this->set_started(posPerimeters))
        return;

    m_print->set_status(15, L("Generating walls"));
    BOOST_LOG_TRIVIAL(info) << "Generating walls..." << log_memory_info();

    // Revert the typed slices into untyped slices, together with the anchors handed to bridges by a previous run.
    for (Layer *layer : m_layers) {
        layer->restore_untyped_slices();
        m_print->throw_if_canceled();
    }
    m_typed_slices = false;
    anchor_bridges_in_neighbours(m_layers, [this]() { m_print->throw_if_canceled(); });

    this->compute_adaptive_merge_groups();

    // compare each layer to the one below, and mark those slices needing
    // one additional inner perimeter, like the top of domed objects-

    // this algorithm makes sure that at least one perimeter is overlapping
    // but we don't generate any extra perimeter if fill density is zero, as they would be floating
    // inside the object - infill_only_where_needed should be the method of choice for printing
    // hollow objects
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id) {
        const PrintRegion &region = this->printing_region(region_id);
        //BBS: remove extra_perimeters, always false
        //if (! region.config().extra_perimeters || region.config().wall_loops == 0 || region.config().sparse_infill_density == 0 || this->layer_count() < 2)
            continue;

        BOOST_LOG_TRIVIAL(debug) << "Generating extra perimeters for region " << region_id << " in parallel - start";
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, m_layers.size() - 1),
            [this, &region, region_id](const tbb::blocked_range<size_t>& range) {
                for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
                    m_print->throw_if_canceled();
                    LayerRegion &layerm                     = *m_layers[layer_idx]->get_region(region_id);
                    const LayerRegion &upper_layerm         = *m_layers[layer_idx+1]->get_region(region_id);
                    const Polygons upper_layerm_polygons    = to_polygons(upper_layerm.slices.surfaces);
                    // Filter upper layer polygons in intersection_ppl by their bounding boxes?
                    // my $upper_layerm_poly_bboxes= [ map $_->bounding_box, @{$upper_layerm_polygons} ];
                    const double total_loop_length      = total_length(upper_layerm_polygons);
                    const coord_t perimeter_spacing     = layerm.flow(frPerimeter).scaled_spacing();
                    const Flow ext_perimeter_flow       = layerm.flow(frExternalPerimeter);
                    const coord_t ext_perimeter_width   = ext_perimeter_flow.scaled_width();
                    const coord_t ext_perimeter_spacing = ext_perimeter_flow.scaled_spacing();

                    for (Surface &slice : layerm.slices.surfaces) {
                        for (;;) {
                            // compute the total thickness of perimeters
                            const coord_t perimeters_thickness = ext_perimeter_width/2 + ext_perimeter_spacing/2
                                + (region.config().wall_loops-1 + slice.extra_perimeters) * perimeter_spacing;
                            // define a critical area where we don't want the upper slice to fall into
                            // (it should either lay over our perimeters or outside this area)
                            const coord_t critical_area_depth = coord_t(perimeter_spacing * 1.5);
                            const Polygons critical_area = diff(
                                offset(slice.expolygon, float(- perimeters_thickness)),
                                offset(slice.expolygon, float(- perimeters_thickness - critical_area_depth))
                            );
                            // check whether a portion of the upper slices falls inside the critical area
                            const Polylines intersection = intersection_pl(to_polylines(upper_layerm_polygons), critical_area);
                            // only add an additional loop if at least 30% of the slice loop would benefit from it
                            if (total_length(intersection) <=  total_loop_length*0.3)
                                break;
                            /*
                            if (0) {
                                require "Slic3r/SVG.pm";
                                Slic3r::SVG::output(
                                    "extra.svg",
                                    no_arrows   => 1,
                                    expolygons  => union_ex($critical_area),
                                    polylines   => [ map $_->split_at_first_point, map $_->p, @{$upper_layerm->slices} ],
                                );
                            }
                            */
                            ++ slice.extra_perimeters;
                        }
                        #ifdef DEBUG
                            if (slice.extra_perimeters > 0)
                                printf("  adding %d more perimeter(s) at layer %zu\n", slice.extra_perimeters, layer_idx);
                        #endif
                    }
                }
            });
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Generating extra perimeters for region " << region_id << " in parallel - end";
    }

    // Multi-diameter: decide the layer merge groups before generating walls, walls and infill share the grouping.
    this->compute_adaptive_merge_groups();
    m_print->throw_if_canceled();

    BOOST_LOG_TRIVIAL(debug) << "Generating perimeters in parallel - start";
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, m_layers.size()),
        [this](const tbb::blocked_range<size_t>& range) {
            for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
                m_print->throw_if_canceled();
                m_layers[layer_idx]->make_perimeters();
            }
        }
    );
    m_print->throw_if_canceled();
    BOOST_LOG_TRIVIAL(debug) << "Generating perimeters in parallel - end";

    this->set_done(posPerimeters);
}

// Multi-diameter (ported from Bambu Studio 2.9.2): a suppressed orphan is sliced but never extruded, so the step above it rests on nothing
// there, while detect_surfaces_type() compared against the sliced step and typed it internal. Type it as the
// bridge it really is, in the outline of the face that was dropped, so bridge detection, the bottom shells over
// it and the slab merged onto that step all see the real bottom.
static void type_bridges_over_suppressed_orphans(const LayerPtrs &layers)
{
    for (size_t layer_idx = 1; layer_idx < layers.size(); ++ layer_idx) {
        const ExPolygons dropped = adaptive_suppressed_orphan_area(*layers[layer_idx - 1]);
        if (dropped.empty())
            continue;
        auto retype = [&dropped](SurfaceCollection &surfaces) {
            Surfaces out;
            bool     changed = false;
            for (const Surface &surface : surfaces.surfaces) {
                ExPolygons bridge;
                if (surface.surface_type == stInternal || surface.surface_type == stInternalSolid)
                    bridge = intersection_ex(ExPolygons{ surface.expolygon }, dropped);
                if (bridge.empty()) {
                    out.emplace_back(surface);
                    continue;
                }
                changed = true;
                for (ExPolygon &expolygon : diff_ex(ExPolygons{ surface.expolygon }, dropped))
                    out.emplace_back(surface, std::move(expolygon));
                for (ExPolygon &expolygon : bridge) {
                    out.emplace_back(surface, std::move(expolygon));
                    out.back().surface_type = stBottomBridge;
                    out.back().bridge_angle = -1;
                }
            }
            if (changed)
                surfaces.surfaces = std::move(out);
        };
        for (LayerRegion *layerm : layers[layer_idx]->regions()) {
            retype(layerm->slices);
            retype(layerm->fill_surfaces);
        }
    }
}

void PrintObject::prepare_infill()
{
    if (! this->set_started(posPrepareInfill))
        return;
    m_print->set_status(25, L("Generating infill regions"));
    if (m_typed_slices) {
        // To improve robustness of detect_surfaces_type() when reslicing (working with typed slices), see GH issue #7442.
        // The preceding step (perimeter generator) only modifies extra_perimeters and the extra perimeters are only used by discover_vertical_shells()
        // with more than a single region. If this step does not use Surface::extra_perimeters or Surface::extra_perimeters is always zero, it is safe
        // to reset to the untyped slices before re-runnning detect_surfaces_type().
        for (Layer* layer : m_layers) {
            layer->restore_untyped_slices_no_extra_perimeters();
            m_print->throw_if_canceled();
        }
        // The walls and the fill regions were generated with the anchors.
        anchor_bridges_in_neighbours(m_layers, [this]() { m_print->throw_if_canceled(); });
    }

    // This will assign a type (top/bottom/internal) to $layerm->slices.
    // Then the classifcation of $layerm->slices is transfered onto
    // the $layerm->fill_surfaces by clipping $layerm->fill_surfaces
    // by the cummulative area of the previous $layerm->fill_surfaces.
    this->detect_surfaces_type();
    m_print->throw_if_canceled();
    if (this->print()->uses_multiple_nozzle_diameters())
        type_bridges_over_suppressed_orphans(m_layers);

    // Decide what surfaces are to be filled.
    // Here the stTop / stBottomBridge / stBottom infill is turned to just stInternal if zero top / bottom infill layers are configured.
    // Also tiny stInternal surfaces are turned to stInternalSolid.
    BOOST_LOG_TRIVIAL(info) << "Preparing fill surfaces..." << log_memory_info();
    for (auto *layer : m_layers)
        for (auto *region : layer->m_regions) {
            region->prepare_fill_surfaces();
            m_print->throw_if_canceled();
        }


    // Add solid fills to ensure the shell vertical thickness.
    this->discover_vertical_shells();
    m_print->throw_if_canceled();

    // Debugging output.
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id) {
        for (const Layer *layer : m_layers) {
            LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("3_discover_vertical_shells-final");
            layerm->export_region_fill_surfaces_to_svg_debug("3_discover_vertical_shells-final");
        } // for each layer
    } // for each region
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */


    // Detect, which fill surfaces are near external layers.
    // They will be split in internal and internal-solid surfaces.
    // The purpose is to add a configurable number of solid layers to support the TOP surfaces
    // and to add a configurable number of solid layers above the BOTTOM / BOTTOMBRIDGE surfaces
    // to close these surfaces reliably.
    //FIXME Vojtech: Is this a good place to add supporting infills below sloping perimeters?
    // Orca: Brought this function call before the process_external_surfaces, to allow bridges over holes to expand more than
    // one perimeter. Example of this is the bridge over the benchy lettering.
    this->discover_horizontal_shells();
    m_print->throw_if_canceled();

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id) {
        for (const Layer *layer : m_layers) {
            LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("5_discover_horizontal_shells-final");
            layerm->export_region_fill_surfaces_to_svg_debug("5_discover_horizontal_shells-final");
        } // for each layer
    } // for each region
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

    // this will detect bridges and reverse bridges
    // and rearrange top/bottom/internal surfaces
    // It produces enlarged overlapping bridging areas.
    //
    // 1) stBottomBridge / stBottom infill is grown by 3mm and clipped by the total infill area. Bridges are detected. The areas may overlap.
    // 2) stTop is grown by 3mm and clipped by the grown bottom areas. The areas may overlap.
    // 3) Clip the internal surfaces by the grown top/bottom surfaces.
    // 4) Merge surfaces with the same style. This will mostly get rid of the overlaps.
    //FIXME This does not likely merge surfaces, which are supported by a material with different colors, but same properties.
    this->process_external_surfaces();
    m_print->throw_if_canceled();

    // Debugging output.
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id) {
        for (const Layer *layer : m_layers) {
            LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("7_process_external_surfaces-final");
            layerm->export_region_fill_surfaces_to_svg_debug("7_process_external_surfaces-final");
        } // for each layer
    } // for each region
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

    // Only active if config->infill_only_where_needed. This step trims the sparse infill,
    // so it acts as an internal support. It maintains all other infill types intact.
    // Here the internal surfaces and perimeters have to be supported by the sparse infill.
    //FIXME The surfaces are supported by a sparse infill, but the sparse infill is only as large as the area to support.
    // Likely the sparse infill will not be anchored correctly, so it will not work as intended.
    // Also one wishes the perimeters to be supported by a full infill.
    this->clip_fill_surfaces();
    m_print->throw_if_canceled();

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id) {
        for (const Layer *layer : m_layers) {
            LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("8_clip_surfaces-final");
            layerm->export_region_fill_surfaces_to_svg_debug("8_clip_surfaces-final");
        } // for each layer
    } // for each region
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

    // Orca: precompute the object's 3D connected bodies for separated infills / per-model
    // centering. Two islands belong to the same body when their slices overlap on adjacent
    // layers; islands that only overlap in top-down projection but never touch (e.g. interleaved
    // chain links) stay separate, matching "split to objects". Each layer island then records
    // the full bounding box of its body, so its infill is centered on that body as if it were
    // sliced alone. Compute this before bridges so anchors and extrusion share the same origin.
    bool needs_separated_components = false;
    for (size_t i = 0; i < this->num_printing_regions(); ++ i) {
        const PrintRegionConfig &rc = this->printing_region(i).config();
        if (rc.separated_infills || rc.center_of_surface_pattern == CenterOfSurfacePattern::Each_Model ||
            (rc.sparse_infill_density > 0 && is_octree_infill_pattern(rc.sparse_infill_pattern))) {
            needs_separated_components = true;
            break;
        }
    }
    // Orca: Fast path: the feature only changes anything when the object is made of more than one
    // connected body. Detect that cheaply the same way as "Split to objects" — more than one
    // model part, or a single part whose mesh is splittable (is_splittable() is cached). A single
    // body already shares the object center, i.e. the default, so skip the connectivity pass.
    if (needs_separated_components) {
        int                parts      = 0;
        const ModelVolume *first_part = nullptr;
        for (const ModelVolume *v : this->model_object()->volumes)
            if (v->is_model_part()) { ++ parts; first_part = v; }
        if (parts <= 1 && ! (first_part != nullptr && first_part->is_splittable()))
            needs_separated_components = false;
    }
    m_separated_body_bboxes.clear();
    for (Layer *layer : m_layers)
        layer->lslices_separated_component_ids.clear();
    if (needs_separated_components) {
        std::vector<const ExPolygons *> islands;
        islands.reserve(m_layers.size());
        for (const Layer *layer : m_layers)
            islands.emplace_back(&layer->lslices);
        size_t                           bodies = 0;
        std::vector<std::vector<size_t>> ids    = connected_bodies(islands, bodies, [this]() { m_print->throw_if_canceled(); });
        // Orca: Merge the bounding boxes of the islands of each body.
        m_separated_body_bboxes.assign(bodies, BoundingBox());
        for (size_t i = 0; i < m_layers.size(); ++ i) {
            Layer *layer = m_layers[i];
            for (size_t a = 0; a < layer->lslices.size(); ++ a)
                m_separated_body_bboxes[ids[i][a]].merge(layer->lslices_bboxes[a]);
            layer->lslices_separated_component_ids = std::move(ids[i]);
        }
    }

    // the following step needs to be done before combination because it may need
    // to remove only half of the combined infill
    this->bridge_over_infill();
    m_print->throw_if_canceled();

    // Multi-diameter: merge the internal fill of every nozzle into its band height before the regular infill
    // combination.
    this->combine_adaptive_infill();
    m_print->throw_if_canceled();

    // combine fill surfaces to honor the "infill every N layers" option
    this->combine_infill();
    m_print->throw_if_canceled();

    this->combine_adaptive_infill();
    m_print->throw_if_canceled();
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id) {
        for (const Layer *layer : m_layers) {
            LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("9_prepare_infill-final");
            layerm->export_region_fill_surfaces_to_svg_debug("9_prepare_infill-final");
        } // for each layer
    } // for each region
    for (const Layer *layer : m_layers) {
        layer->export_region_slices_to_svg_debug("9_prepare_infill-final");
        layer->export_region_fill_surfaces_to_svg_debug("9_prepare_infill-final");
    } // for each layer
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

    this->set_done(posPrepareInfill);
}

void PrintObject::infill()
{
    // prerequisites
    this->prepare_infill();

    if (this->set_started(posInfill)) {
        m_print->set_status(35, L("Generating infill toolpath"));

        BOOST_LOG_TRIVIAL(debug) << "Filling layers in parallel - start";
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, m_layers.size()),
            [this](const tbb::blocked_range<size_t>& range) {
                for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
                    m_print->throw_if_canceled();
                    m_layers[layer_idx]->make_fills(&m_adaptive_fill_octrees, this->m_lightning_generator.get());
                }
            }
        );
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Filling layers in parallel - end";
        /*  we could free memory now, but this would make this step not idempotent
        ### $_->fill_surfaces->clear for map @{$_->regions}, @{$object->layers};
        */
        this->set_done(posInfill);
    }
}

void PrintObject::ironing()
{
    if (this->set_started(posIroning)) {
        BOOST_LOG_TRIVIAL(debug) << "Ironing in parallel - start";
        tbb::parallel_for(
            // Ironing starting with layer 0 to support ironing all surfaces.
            tbb::blocked_range<size_t>(0, m_layers.size()),
            [this](const tbb::blocked_range<size_t>& range) {
                for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
                    m_print->throw_if_canceled();
                    m_layers[layer_idx]->make_ironing();
                }
            }
        );
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Ironing in parallel - end";
        this->set_done(posIroning);
    }
}

bool PrintObject::precise_z_height() const
{
    return m_config.precise_z_height.value && !m_print->precise_z_height_overridden();
}

bool PrintObject::need_z_contouring() const
{
    size_t num_regions = this->num_printing_regions();
    for (size_t region_id = 0; region_id < num_regions; region_id++) {
        if (this->printing_region(region_id).config().zaa_enabled)
            return true;
    }

    return false;
}

void PrintObject::contour_z()
{
    if (!this->set_started(posContouring)) {
        return;
    }

    m_print->set_status(40, L("Z contouring"));
    BOOST_LOG_TRIVIAL(debug) << "Contouring in parallel - start";

    TriangleMesh mesh = this->m_model_object->raw_mesh();
    // A PrintObject groups the instances that share their whole transformation but the XY shift: an
    // instance rotated, scaled or mirrored differently is a PrintObject of its own. So the first
    // instance stands for all of them.
    const ModelInstance *inst = m_instances.front().model_instance;
    Point                    center_offset = this->center_offset();
    Geometry::Transformation trans = inst->get_transformation();

    double z = this->m_model_object->min_z();
    trans.set_offset(Vec3d(-unscale<double>(center_offset.x()), -unscale<double>(center_offset.y()), 0));
    mesh.transform(trans.get_matrix());

    sla::IndexedMesh imesh(mesh);
    imesh.ground_level_offset(-z);

    std::mutex mtx;
    size_t completed = 0;
    tbb::parallel_for(
        // Contouring starting with layer second layer to avoid build plate collision
        tbb::blocked_range<size_t>(1, m_layers.size()),
        [&, this](const tbb::blocked_range<size_t>& range) {
            for (size_t layer_idx = range.begin(); layer_idx < range.end(); layer_idx++) {
                m_print->throw_if_canceled();
                m_layers[layer_idx]->make_contour_z(imesh);

                std::scoped_lock lock(mtx);
                completed++;
                // TRN Slicing status: layers done, total layers, percentage done.
                std::string msg = (boost::format(L("Z contoured layer %d/%d (%d%%)")) % (completed) % m_layers.size() % int(double(completed) / m_layers.size() * 100)).str();
                m_print->set_status(40, msg);
            }
        }
    );
    m_print->throw_if_canceled();
    BOOST_LOG_TRIVIAL(debug) << "Contouring in parallel - end";

    this->set_done(posContouring);
}

// BBS
void PrintObject::clear_overhangs_for_lift()
{
    if (!m_shared_object) {
        for (Layer* l : m_layers)
            l->loverhangs.clear();
    }
}

static const float g_min_overhang_percent_for_lift = 0.3f;

void PrintObject::detect_overhangs_for_lift()
{
    if (this->set_started(posDetectOverhangsForLift)) {
        const double nozzle_diameter = m_print->config().nozzle_diameter.get_at(0);
        const coordf_t line_width = this->config().get_abs_value("line_width", nozzle_diameter);

        const float min_overlap = line_width * g_min_overhang_percent_for_lift;
        size_t num_layers = this->layer_count();
        size_t num_raft_layers = m_slicing_params.raft_layers();

        m_print->set_status(71, L("Detect overhangs for auto-lift"));

        this->clear_overhangs_for_lift();

        tbb::spin_mutex layer_storage_mutex;
        tbb::parallel_for(tbb::blocked_range<size_t>(num_raft_layers + 1, num_layers),
            [this, min_overlap, line_width](const tbb::blocked_range<size_t>& range)
            {
                for (size_t layer_id = range.begin(); layer_id < range.end(); ++layer_id) {
                    Layer& layer = *m_layers[layer_id];
                    Layer& lower_layer = *layer.lower_layer;

                    ExPolygons overhangs = diff_ex(layer.lslices, offset_ex(lower_layer.lslices, scale_(min_overlap)));
                    layer.loverhangs = offset2_ex(overhangs, -0.1f * scale_(line_width), 0.1f * scale_(line_width));
                    layer.loverhangs_bbox = get_extents(layer.loverhangs);
                }
            });

        this->set_done(posDetectOverhangsForLift);
    }
}

void PrintObject::generate_support_material(bool with_belt_brim)
{
    if (this->set_started(posSupportMaterial)) {
        this->clear_support_layers();
        // With supports only enforced on the first layers, the tree supports detect no overhangs and use what the
        // layers hold. Clear what posDetectOverhangsForLift left there in the previous slice. It runs again after this
        // step.
        this->clear_overhangs_for_lift();

        if(!has_support() && !m_print->get_no_check_flag()) {
            // BBS: pop a warning if objects have significant amount of overhangs but support material is not enabled
            // Note: we also need to pop warning if support is disabled and only raft is enabled
            m_print->set_status(50, L("Checking support necessity"));
            typedef std::chrono::high_resolution_clock clock_;
            typedef std::chrono::duration<double, std::ratio<1> > second_;
            std::chrono::time_point<clock_> t0{ clock_::now() };

            SupportNecessaryType sntype = this->is_support_necessary();

            double duration{ std::chrono::duration_cast<second_>(clock_::now() - t0).count() };
            BOOST_LOG_TRIVIAL(info) << std::fixed << std::setprecision(0) << "is_support_necessary takes " << duration << " secs.";

            if (sntype != NoNeedSupp) {
                std::map<SupportNecessaryType, std::string> messages = {
                    {SharpTail,L("It seems object %1% has floating regions. Please re-orient the object or enable support generation.")},
                    {Cantilever,L("It seems object %1% has a floating cantilever. Please re-orient the object or enable support generation.")},
                    {LargeOverhang,L("It seems object %1% has large overhangs. Please re-orient the object or enable support generation.")} };
                std::string warning_message = Slic3r::format(messages[sntype], this->model_object()->name);
                this->active_step_add_warning(PrintStateBase::WarningLevel::NON_CRITICAL, warning_message, PrintStateBase::SlicingNeedSupportOn);
            }

#if 0
            // Printing without supports. Empty layer means some objects or object parts are levitating,
            // therefore they cannot be printed without supports.
            for (const Layer *layer : m_layers)
                if (layer->empty())
                    throw Slic3r::SlicingError("Levitating objects cannot be printed without supports.");
#endif
        }

        if ((this->has_support() && m_layers.size() > 1) || (this->has_raft() && !m_layers.empty())) {
            m_print->set_status(50, L("Generating support"));

            this->_generate_support_material();
            m_print->throw_if_canceled();
        }
        // Orca: the tree support collision/avoidance caches and support nodes are only used while this step runs
        // (detect_overhangs() rebuilds them from scratch), so don't keep them resident until the next slice.
        this->clear_tree_support_preview_cache();
        // Belt brim rides here rather than in the brim step because its apron
        // prologue introduces print_z values below the object's first layer, and
        // those must exist before ToolOrdering is built at psWipeTower - one step
        // ahead of psSkirtBrim.  The brim options already invalidate
        // posSupportMaterial, so this needs no extra invalidation edges.
        m_belt_brim_pending = true;
        if (with_belt_brim)
            this->generate_belt_brim();
        this->set_done(posSupportMaterial);
    }
}

void PrintObject::generate_belt_brim()
{
    if (! m_belt_brim_pending)
        return;
    // belt_brim_obstacles() looks up the layers and support layers of every object
    // on the plate by print_z.  Another object's support step rebuilds those (and
    // temporarily shifts its layer Z values), so this must not overlap with it.
    make_belt_brim(*this);
    m_print->throw_if_canceled();
    m_belt_brim_pending = false;
}

void PrintObject::estimate_curled_extrusions()
{
    if (this->set_started(posEstimateCurledExtrusions)) {
        const auto any_region_enables = [this](ConfigOptionBoolsNullable PrintRegionConfig::*option) {
            return std::any_of(this->print()->m_print_regions.begin(), this->print()->m_print_regions.end(),
                               [option](const PrintRegion* region) { return any_enabled(region->config().*option); });
        };
        // Only the slowdown for curled perimeters reads the curled lines, and they stay empty unless some region has overhang speed on.
        if (any_region_enables(&PrintRegionConfig::enable_overhang_speed) &&
            any_region_enables(&PrintRegionConfig::slowdown_for_curled_perimeters)) {

            // Estimate curling of support material and add it to the malformaition lines of each layer
            float support_flow_width = support_material_flow(this, this->config().layer_height).width();
            SupportSpotsGenerator::Params params{this->print()->m_config.filament_type.values,
                                                 /*float(this->print()->default_object_config().inner_wall_acceleration.getFloat()),*/
                                                 this->config().raft_layers.getInt(), this->config().brim_type.value,
                                                 float(this->config().brim_width.getFloat())};
            SupportSpotsGenerator::estimate_malformations(this->layers(), params);
            m_print->throw_if_canceled();
        } else {
            for (Layer *layer : m_layers)
                layer->curled_lines.clear();
        }
        //this->set_done(posEstimateCurledExtrusions);
    }
}

void PrintObject::simplify_extrusion_path()
{
    if (this->set_started(posSimplifyPath)) {
        m_print->set_status(75, L("Optimizing toolpath"));
        BOOST_LOG_TRIVIAL(debug) << "Simplify extrusion path of object in parallel - start";
        //BBS: infill and walls
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, m_layers.size()),
            [this](const tbb::blocked_range<size_t>& range) {
                for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
                    m_print->throw_if_canceled();
                    m_layers[layer_idx]->simplify_wall_extrusion_path();
                }
            }
        );
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Simplify wall extrusion path of object in parallel - end";
        this->set_done(posSimplifyPath);
    }

    if (this->set_started(posSimplifyInfill)) {
        m_print->set_status(75, L("Optimizing toolpath"));
        BOOST_LOG_TRIVIAL(debug) << "Simplify infill extrusion path of object in parallel - start";
        //BBS: infills
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, m_layers.size()),
            [this](const tbb::blocked_range<size_t>& range) {
                for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++layer_idx) {
                    m_print->throw_if_canceled();
                    m_layers[layer_idx]->simplify_infill_extrusion_path();
                }
            }
        );
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Simplify infill extrusion path of object in parallel - end";
        this->set_done(posSimplifyInfill);
    }

    if (this->set_started(posSimplifySupportPath)) {
        m_print->set_status(75, L("Optimizing toolpath"));
        BOOST_LOG_TRIVIAL(debug) << "Simplify extrusion path of support in parallel - start";
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, m_support_layers.size()),
            [this](const tbb::blocked_range<size_t>& range) {
                for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
                    m_print->throw_if_canceled();
                    m_support_layers[layer_idx]->simplify_support_extrusion_path();
                }
            }
        );
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Simplify extrusion path of support in parallel - end";
        this->set_done(posSimplifySupportPath);
    }
}

// Orca: Separated body of the island containing a point of a layer, else of the island outline nearest within 1 mm, or -1.
static int separated_body_at(const Layer &layer, const Point &point)
{
    int    body = -1;
    double best = scaled<double>(1.);
    for (size_t i = 0; i < layer.lslices.size() && i < layer.lslices_separated_component_ids.size() && best > 0.; ++ i) {
        BoundingBox bbox = layer.lslices_bboxes[i];
        bbox.offset(coord_t(best));
        if (! bbox.contains(point))
            continue;
        const double dist = layer.lslices[i].contains(point) ? 0. : (layer.lslices[i].point_projection(point) - point).cast<double>().norm();
        if (dist < best) {
            best = dist;
            body = int(layer.lslices_separated_component_ids[i]);
        }
    }
    return body;
}

// Orca: The object mesh in the octree frame split by separated body. Each connected component goes to the body
// most of its sampled triangles lie on, sampled a layer height inside the solid at the layer nearest to them.
static std::vector<indexed_triangle_set> split_mesh_by_body(const PrintObject &object, const indexed_triangle_set &mesh, size_t num_bodies)
{
    const Eigen::Matrix3d             to_object = FillAdaptive::transform_to_world().toRotationMatrix();
    const double                      inset     = object.config().layer_height.value;
    std::vector<indexed_triangle_set> bodies(num_bodies);
    for (const indexed_triangle_set &component : its_split(mesh)) {
        std::vector<size_t> votes(num_bodies, 0);
        const size_t        step = std::max<size_t>(1, component.indices.size() / 8);
        for (size_t i = 0; i < component.indices.size(); i += step) {
            const stl_triangle_vertex_indices &tri = component.indices[i];
            const Vec3d a = component.vertices[tri[0]].cast<double>(), b = component.vertices[tri[1]].cast<double>(),
                        d = component.vertices[tri[2]].cast<double>();
            const Vec3d  normal = (b - a).cross(d - a);
            const double area2  = normal.norm();
            const Vec3d  c = to_object * ((a + b + d) / 3. - (area2 > 0. ? Vec3d(normal * (inset / area2)) : Vec3d::Zero()));
            size_t lo = 0, hi = object.layer_count();
            while (lo < hi) {
                const size_t mid = (lo + hi) / 2;
                if (object.get_layer(int(mid))->slice_z < c.z())
                    lo = mid + 1;
                else
                    hi = mid;
            }
            if (lo == object.layer_count() || (lo > 0 && c.z() - object.get_layer(int(lo) - 1)->slice_z < object.get_layer(int(lo))->slice_z - c.z()))
                -- lo;
            if (const int body = separated_body_at(*object.get_layer(int(lo)), Point(scaled<coord_t>(c.x()), scaled<coord_t>(c.y()))); body >= 0)
                ++ votes[body];
        }
        if (const auto best = std::max_element(votes.begin(), votes.end()); *best > 0)
            its_merge(bodies[best - votes.begin()], component);
    }
    return bodies;
}

FillAdaptive::RegionOctrees PrintObject::prepare_adaptive_infill_data(
    const std::vector<std::pair<const Surface *, const Layer *>> &surfaces_w_layer) const
{
    using namespace FillAdaptive;

    // Orca: Each region fills with the octrees of its own line spacing, shared by the regions of equal spacing.
    const std::vector<double>            line_spacing = adaptive_fill_line_spacing(*this);
    std::vector<std::pair<double, bool>> spacings; // Line spacing, support cubic.
    RegionOctrees                        octrees;
    octrees.region_set.assign(line_spacing.size(), -1);
    for (size_t region_id = 0; region_id < line_spacing.size(); ++ region_id)
        if (line_spacing[region_id] > 0.) {
            const std::pair<double, bool> spacing(line_spacing[region_id], this->printing_region(region_id).config().sparse_infill_pattern == ipSupportCubic);
            const auto                    it = std::find(spacings.begin(), spacings.end(), spacing);
            octrees.region_set[region_id]    = int(it - spacings.begin());
            if (it == spacings.end())
                spacings.push_back(spacing);
        }
    if (spacings.empty() || this->layers().empty())
        return {};
    octrees.sets.resize(spacings.size());

    indexed_triangle_set mesh = this->model_object()->raw_indexed_triangle_set();
    // Rotate mesh and build octree on it with axis-aligned (standart base) cubes.
    auto to_octree = transform_to_octree().toRotationMatrix();
    // Overhangs below are placed at Layer::bottom_z(), which includes the belt global Z offset.
    Transform3d object_trafo = this->trafo_sliced();
    object_trafo.translation().z() += m_belt_global_z_offset;
    its_transform(mesh, to_octree * object_trafo, true);

    // Triangulate internal bridging surfaces.
    std::vector<std::vector<Vec3d>> overhangs(std::max(surfaces_w_layer.size(), size_t(1)));
    // ^ make sure vector is not empty, even with no briding surfaces we still want to build the adaptive trees later, some continue normally
    tbb::parallel_for(tbb::blocked_range<int>(0, surfaces_w_layer.size()),
        [this, &to_octree, &overhangs, &surfaces_w_layer](const tbb::blocked_range<int> &range) {
            PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
            for (int surface_idx = range.begin(); surface_idx < range.end(); ++surface_idx) {
                std::vector<Vec3d> &out = overhangs[surface_idx];
                m_print->throw_if_canceled();
                append(out, triangulate_expolygon_3d(surfaces_w_layer[surface_idx].first->expolygon,
                                                   float(surfaces_w_layer[surface_idx].second->bottom_z())));
                for (Vec3d &p : out)
                    p = (to_octree * p).eval();
            }
        });

    // Orca: Each body gets the octree it has when sliced on its own, from its own triangles, for each line spacing
    // its regions fill with. Body num_bodies stands for the whole object, which serves an object of a single body
    // and the surfaces of bodies that have no octree of their own.
    const size_t                           num_bodies = m_separated_body_bboxes.size();
    std::vector<std::pair<size_t, size_t>> to_build; // Set, body.
    std::vector<indexed_triangle_set>      body_meshes;
    std::vector<std::vector<Vec3d>>        body_overhangs(num_bodies);
    if (num_bodies > 1) {
        body_meshes = split_mesh_by_body(*this, mesh, num_bodies);
        for (size_t i = 0; i < surfaces_w_layer.size(); ++ i)
            if (const int body = separated_body_at(*surfaces_w_layer[i].second, surfaces_w_layer[i].first->expolygon.contour.points.front()); body >= 0)
                append(body_overhangs[body], overhangs[i]);
        std::vector<std::vector<char>> fills(spacings.size(), std::vector<char>(num_bodies + 1, false));
        for (const Layer *layer : m_layers)
            for (size_t region_id = 0; region_id < layer->regions().size() && region_id < octrees.region_set.size(); ++ region_id)
                if (const int set = octrees.region_set[region_id]; set >= 0)
                    for (const Surface &surface : layer->regions()[region_id]->fill_surfaces) {
                        const int body = separated_body_at(*layer, surface.expolygon.contour.points.front());
                        fills[set][body >= 0 && ! body_meshes[body].indices.empty() ? size_t(body) : num_bodies] = true;
                    }
        for (size_t set = 0; set < spacings.size(); ++ set) {
            octrees.sets[set].bodies.resize(num_bodies);
            for (size_t body = 0; body <= num_bodies; ++ body)
                if (fills[set][body])
                    to_build.emplace_back(set, body);
        }
    } else
        for (size_t set = 0; set < spacings.size(); ++ set)
            to_build.emplace_back(set, num_bodies);

    // and gather them.
    for (size_t i = 1; i < overhangs.size(); ++ i)
        append(overhangs.front(), std::move(overhangs[i]));

    tbb::parallel_for(tbb::blocked_range<size_t>(0, to_build.size()), [&](const tbb::blocked_range<size_t> &range) {
        for (size_t i = range.begin(); i < range.end(); ++ i) {
            m_print->throw_if_canceled();
            const auto [set, body] = to_build[i];
            const bool object      = body == num_bodies;
            (object ? octrees.sets[set].object : octrees.sets[set].bodies[body]) =
                build_octree(object ? mesh : body_meshes[body], object ? overhangs.front() : body_overhangs[body], spacings[set].first,
                             spacings[set].second);
        }
    });
    return octrees;
}

FillLightning::GeneratorPtr PrintObject::prepare_lightning_infill_data()
{
    bool has_lightning_infill = false;
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
        if (const PrintRegionConfig& config = this->printing_region(region_id).config(); config.sparse_infill_density > 0 && config.sparse_infill_pattern == ipLightning) {
            has_lightning_infill = true;
            break;
        }

    return has_lightning_infill ? FillLightning::build_generator(std::as_const(*this), [this]() -> void { this->throw_if_canceled(); }) : FillLightning::GeneratorPtr();
}

AdaptiveInfillFields PrintObject::prepare_adaptive_infill_fields() const
{
    AdaptiveInfillFields fields;
    std::array<bool, size_t(AdaptiveInfillMode::Count)> modes{};
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id)
        if (const PrintRegionConfig &config = this->printing_region(region_id).config();
            config.sparse_infill_density > 0 && config.sparse_infill_density < 100 && is_adaptive_infill_pattern(config.sparse_infill_pattern))
            modes[size_t(config.adaptive_infill_mode.value)] = true;
    modes[size_t(AdaptiveInfillMode::Disabled)] = false;
    if (std::find(modes.begin(), modes.end(), true) == modes.end() || m_layers.empty())
        return fields;

    std::vector<AdaptiveInfillField::Slice> slices;
    slices.reserve(m_layers.size());
    BoundingBox bbox;
    for (const Layer *layer : m_layers) {
        slices.push_back({layer->bottom_z(), layer->print_z, &layer->lslices});
        bbox.merge(get_extents(layer->lslices));
    }
    if (!bbox.defined)
        return fields;
    for (size_t mode = 0; mode < modes.size(); ++mode) {
        if (!modes[mode])
            continue;
        // Without a field, the infill falls back to the regular pattern.
        auto field = std::make_unique<AdaptiveInfillField>(slices, bbox, AdaptiveInfillMode(mode), [this]() { m_print->throw_if_canceled(); });
        if (!field->empty())
            fields[mode] = std::move(field);
    }
    return fields;
}

void PrintObject::clear_layers()
{
    if (!m_shared_object) {
        for (Layer *l : m_layers)
            delete l;
        m_layers.clear();
        for (Layer *l : m_belt_truncated_layers)
            delete l;
        m_belt_truncated_layers.clear();
        // Fills dropped for plastic saving are owned by the stash while they sit
        // outside their layer's collection, so they are freed here too. Order
        // matters only in that these point at layers deleted just above, and we
        // never dereference the layer -- just the entity.
        for (const BeltDroppedFill &d : m_belt_dropped_fills)
            delete d.entity;
        m_belt_dropped_fills.clear();
    }
}

Layer* PrintObject::add_layer(int id, coordf_t height, coordf_t print_z, coordf_t slice_z)
{
    m_layers.emplace_back(new Layer(id, this, height, print_z, slice_z));
    return m_layers.back();
}

const SupportLayer* PrintObject::get_support_layer_at_printz(coordf_t print_z, coordf_t epsilon) const
{
    coordf_t limit = print_z - epsilon;
    auto it = Slic3r::lower_bound_by_predicate(m_support_layers.begin(), m_support_layers.end(), [limit](const SupportLayer* layer) { return layer->print_z < limit; });
    return (it == m_support_layers.end() || (*it)->print_z > print_z + epsilon) ? nullptr : *it;
}

SupportLayer* PrintObject::get_support_layer_at_printz(coordf_t print_z, coordf_t epsilon)
{
    return const_cast<SupportLayer*>(std::as_const(*this).get_support_layer_at_printz(print_z, epsilon));
}

void PrintObject::clear_support_layers()
{
    if (!m_shared_object) {
        for (SupportLayer* l : m_support_layers)
            delete l;
        m_support_layers.clear();
        for (auto l : m_layers) {
            l->sharp_tails.clear();
            l->sharp_tails_height.clear();
            l->cantilevers.clear();
        }
    }
    // Belt brim is owned by the same step, so it must die with it or an
    // invalidate-without-rerun would leave stale bands (and stale prologue Zs)
    // behind.  Unconditional: unlike support layers it is never shared.
    this->clear_belt_brim();
}

// Belt brim ------------------------------------------------------------------
//
// The tilt test is answered from the print CONFIG, not from SlicingParameters:
// invalidating posSupportMaterial clears m_slicing_params.valid, and this is
// queried from Print::process() dispatch, Brim.cpp and the G-code emitter, where
// a stale zero shear factor would silently drop the brim.  BeltBrim.cpp itself
// reads the real belt floor through BeltFloorContext, where the parameters are
// guaranteed current.
bool PrintObject::has_belt_brim() const
{
    if (! m_print->has_tilted_belt())
        return false;
    // The purge prism is sacrificial and sits at the plate's edge; its generator sets no_brim, and
    // this keeps it brimless whatever its config says, so a brim on the parts never blocks purging.
    if (m_config.belt_purge_tower_object.value)
        return false;
    if (m_config.brim_type == btNoBrim)
        return false;
    // An inner-only brim has no leading/extra geometry: leading_brim_length and
    // extra_brim_width both widen the OUTER ring, which btInnerOnly never emits, so it
    // produces nothing unless brim_width itself is positive.  Every other brim type is
    // satisfied by any one of the three widths.  Requiring the width here (instead of
    // "any width") stops has_belt_brim() - and therefore Print::validate() - from
    // rejecting the prime tower / spiral vase for a brim that would never be drawn.
    if (m_config.brim_type == btInnerOnly) {
        if (m_config.brim_width.value <= 0.)
            return false;
    } else if (m_config.brim_width.value <= 0. && m_config.leading_brim_length.value <= 0.
               && m_config.extra_brim_width.value <= 0.) {
        return false;
    }
    return ! this->has_raft();
}

unsigned int PrintObject::belt_brim_filament() const
{
    // 1-based, matching PrintRegion::outer_wall_filament_id and the raw values pushed
    // into LayerTools::extruders in ToolOrdering::collect_extruders (the whole list is
    // reindexed to 0-based later).  The chosen brim filament, else the lowest positive
    // outer-wall filament over the printing regions; 1 when none is explicitly set.
    if (m_config.brim_filament_id.value > 0)
        return (unsigned int)m_config.brim_filament_id.value;
    unsigned int brim_filament = 0;
    for (size_t i = 0; i < this->num_printing_regions(); ++ i) {
        const unsigned int f = this->printing_region(i).config().outer_wall_filament_id.value;
        if (f > 0 && (brim_filament == 0 || f < brim_filament))
            brim_filament = f;
    }
    return brim_filament == 0 ? 1u : brim_filament;
}

void PrintObject::clear_belt_brim()
{
    m_belt_brim_by_layer.clear();
    m_belt_brim_areas_by_layer.clear();
    m_belt_brim_prologue.clear();
}

void PrintObject::set_belt_brim(std::vector<ExtrusionEntityCollection> &&by_layer,
                                std::vector<ExPolygons>                &&areas,
                                std::vector<BeltBrimBand>              &&prologue)
{
    m_belt_brim_by_layer       = std::move(by_layer);
    m_belt_brim_areas_by_layer = std::move(areas);
    m_belt_brim_prologue       = std::move(prologue);
}

std::shared_ptr<TreeSupportData> PrintObject::alloc_tree_support_preview_cache()
{
    if (!m_tree_support_preview_cache) {
        const coordf_t xy_distance = m_config.support_object_xy_distance.value;
        m_tree_support_preview_cache = std::make_shared<TreeSupportData>(*this, xy_distance, g_config_tree_support_collision_resolution);
    }

    return m_tree_support_preview_cache;
}

SupportLayer* PrintObject::add_tree_support_layer(int id, coordf_t height, coordf_t print_z, coordf_t slice_z)
{
    m_support_layers.emplace_back(new SupportLayer(id, 0, this, height, print_z, slice_z));
    m_support_layers.back()->support_type = stInnerTree;
    return m_support_layers.back();
}

SupportLayer* PrintObject::add_support_layer(int id, int interface_id, coordf_t height, coordf_t print_z)
{
    m_support_layers.emplace_back(new SupportLayer(id, interface_id, this, height, print_z, -1));
    return m_support_layers.back();
}

SupportLayerPtrs::iterator PrintObject::insert_support_layer(SupportLayerPtrs::iterator pos, size_t id, size_t interface_id, coordf_t height, coordf_t print_z, coordf_t slice_z)
{
    return m_support_layers.insert(pos, new SupportLayer(id, interface_id, this, height, print_z, slice_z));
}

// Called by Print::apply().
// This method only accepts PrintObjectConfig and PrintRegionConfig option keys.
bool PrintObject::invalidate_state_by_config_options(
    const ConfigOptionResolver &old_config, const ConfigOptionResolver &new_config, const std::vector<t_config_option_key> &opt_keys)
{
    if (opt_keys.empty())
        return false;

    std::vector<PrintObjectStep> steps;
    bool invalidated = false;
    for (const t_config_option_key &opt_key : opt_keys) {
        if (   opt_key == "brim_width"
            || opt_key == "leading_brim_length"
            || opt_key == "extra_brim_width"
            || opt_key == "brim_object_gap"
            || opt_key == "brim_use_efc_outline"
            || opt_key == "brim_type"
            || opt_key == "brim_ears_max_angle"
            || opt_key == "brim_ears_detection_length"
            || opt_key == "brim_ears_outer_only"
            // BBS: brim generation depends on printing speed
            || opt_key == "outer_wall_speed"
            || opt_key == "small_perimeter_speed"
            || opt_key == "small_perimeter_threshold"
            || opt_key == "small_support_perimeter_speed"
            || opt_key == "small_support_perimeter_threshold"
            || opt_key == "sparse_infill_speed"
            || opt_key == "inner_wall_speed"
            || opt_key == "support_speed"
            || opt_key == "internal_solid_infill_speed"
            || opt_key == "top_surface_speed"
            || opt_key == "outer_wall_volumetric_flow"
            || opt_key == "inner_wall_volumetric_flow"
            || opt_key == "sparse_infill_volumetric_flow"
            || opt_key == "internal_solid_infill_volumetric_flow"
            || opt_key == "top_surface_volumetric_flow"
            || opt_key == "support_volumetric_flow") {
            // Brim is printed below supports, support invalidates brim and skirt.
            steps.emplace_back(posSupportMaterial);
            if (opt_key == "brim_type" || opt_key == "brim_width") {
                // Regenerate the walls when the brim starts or stops putting the first layer's outer walls first.
                auto outer_walls_first = [](const ConfigOptionResolver &config) {
                    return brim_puts_outer_walls_first(config.option<ConfigOptionEnum<BrimType>>("brim_type")->value,
                                                       config.option<ConfigOptionFloat>("brim_width")->value);
                };
                if (outer_walls_first(old_config) != outer_walls_first(new_config))
                    steps.emplace_back(posPerimeters);
            }
        } else if (
               opt_key == "wall_loops"
            || opt_key == "alternate_extra_wall"
            || opt_key == "top_one_wall_type"
            || opt_key == "min_width_top_surface"
            || opt_key == "only_one_wall_first_layer"
            || opt_key == "only_one_wall_bottom"
            || opt_key == "extra_perimeters_on_overhangs"
            || opt_key == "detect_overhang_wall"
            || opt_key == "initial_layer_line_width"
            || opt_key == "inner_wall_line_width"
            // Overhanging walls are as wide as the bridge lines.
            || opt_key == "bridge_line_width"
            || opt_key == "infill_wall_overlap"
            || opt_key == "top_bottom_infill_wall_overlap"
            || opt_key == "seam_gap"
            || opt_key == "role_based_wipe_speed"
            || opt_key == "wipe_on_loops"
            || opt_key == "wipe_speed"
            || opt_key == "gap_infill_volumetric_flow"
            // Layer::is_perimeter_compatible() groups the walls of regions by these.
            || opt_key == "allow_overhang_speedup"
            || opt_key == "overhang_0_4_speed") {
            steps.emplace_back(posPerimeters);
        } else if (
            opt_key == "small_area_infill_flow_compensation_model") {
            steps.emplace_back(posSlice);
        } else if (opt_key == "gap_infill_speed"
            || opt_key == "filter_out_gap_fill" ) {
            // Return true if gap-fill speed has changed from zero value to non-zero or from non-zero value to zero.
            // todo multi_extruders: Parameter migration between single and double extruder printers
            auto is_gap_fill_changed_state_due_to_speed = [&opt_key, &old_config, &new_config]() -> bool {
                if (opt_key == "gap_infill_speed") {
                    const auto *old_gap_fill_speed = old_config.option<ConfigOptionFloatsNullable>(opt_key);
                    const auto *new_gap_fill_speed = new_config.option<ConfigOptionFloatsNullable>(opt_key);
                    assert(old_gap_fill_speed && new_gap_fill_speed);
                    return (old_gap_fill_speed->values.size() != new_gap_fill_speed->values.size())
                        || (old_gap_fill_speed->values != new_gap_fill_speed->values);
                }
                return false;
            };

            // Filtering of unprintable regions in multi-material segmentation depends on if gap-fill is enabled or not.
            // So step posSlice is invalidated when gap-fill was enabled/disabled by option "filter_out_gap_fill" or by
            // changing "gap_infill_speed" to force recomputation of the multi-material segmentation.
            if (this->is_mm_painted() && (opt_key == "filter_out_gap_fill" && (opt_key == "gap_infill_speed" && is_gap_fill_changed_state_due_to_speed())))
                steps.emplace_back(posSlice);
            steps.emplace_back(posPerimeters);
        } else if (
               opt_key == "layer_height"
            || opt_key == "extruder_layer_height"
            || opt_key == "mmu_segmented_region_max_width"
            || opt_key == "mmu_segmented_region_interlocking_depth"
            || opt_key == "raft_layers"
            || opt_key == "raft_contact_distance"
            || opt_key == "slice_closing_radius"
            || opt_key == "slicing_mode"
            || opt_key == "slowdown_for_curled_perimeters"
            || opt_key == "make_overhang_printable"
            || opt_key == "make_overhang_printable_angle"
            || opt_key == "make_overhang_printable_hole_size"
            || opt_key == "interlocking_beam"
            || opt_key == "interlocking_orientation"
            || opt_key == "interlocking_beam_layer_count"
            || opt_key == "interlocking_depth"
            || opt_key == "interlocking_boundary_avoidance"
            || opt_key == "interlocking_beam_width") {
            steps.emplace_back(posSlice);
		} else if (
               opt_key == "elefant_foot_compensation"
            || opt_key == "elefant_foot_compensation_layers"
            || opt_key == "elefant_foot_layers_density"
            || opt_key == "support_top_z_distance"
            || opt_key == "support_bottom_z_distance"
            || opt_key == "xy_hole_compensation"
            || opt_key == "xy_contour_compensation"
            //BBS: [Arthur] the following params affect bottomBridge surface type detection
            || opt_key == "support_type"
            || opt_key == "bridge_no_support"
            || opt_key == "max_bridge_length"
            || opt_key == "support_interface_top_layers"
            || opt_key == "support_critical_regions_only"
            || opt_key == "hole_to_polyhole"
            || opt_key == "hole_to_polyhole_threshold"
            || opt_key == "hole_to_polyhole_twisted"
            || opt_key == "hole_to_polyhole_max_edges"
            ) {
            steps.emplace_back(posSlice);
        } else if (opt_key == "enable_support") {
            steps.emplace_back(posSupportMaterial);
            // Orca: with supports, Auto picks no waves for the bridges.
            for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id) {
                const PrintRegionConfig &config = this->printing_region(region_id).config();
                if (config.bridge_pattern == ipAuto || config.cantilever_bridge_pattern == ipAuto)
                    steps.emplace_back(posInfill);
            }
            if (m_config.support_top_z_distance == 0.) {
            	// Enabling / disabling supports while soluble support interface is enabled.
            	// This changes the bridging logic (bridging enabled without supports, disabled with supports).
            	// Reset everything.
            	// See GH #1482 for details.
	            steps.emplace_back(posSlice);
	        }
        } else if (
        	   opt_key == "support_type"
            || opt_key == "support_angle"
            || opt_key == "support_on_build_plate_only"
            || opt_key == "support_critical_regions_only"
            || opt_key == "support_remove_small_overhang"
            || opt_key == "enforce_support_layers"
            || opt_key == "support_filament"
            || opt_key == "support_line_width"
            || opt_key == "support_interface_top_layers"
            || opt_key == "support_interface_bottom_layers"
            || opt_key == "support_interface_pattern"
            || opt_key == "support_interface_loop_pattern"
            || opt_key == "support_interface_filament"
            || opt_key == "support_interface_not_for_body"
            || opt_key == "support_interface_spacing"
            || opt_key == "support_bottom_interface_spacing" //BBS
            || opt_key == "support_base_pattern"
            || opt_key == "support_style"
            || opt_key == "support_object_xy_distance"
            || opt_key == "support_object_first_layer_gap"
            || opt_key == "support_base_pattern_spacing"
            || opt_key == "support_expansion"
            || opt_key == "independent_support_layer_height" // Orca
            || opt_key == "support_threshold_angle"
            || opt_key == "support_threshold_overlap"
            || opt_key == "support_ironing"
            || opt_key == "support_ironing_pattern"
            || opt_key == "support_ironing_flow"
            || opt_key == "support_ironing_spacing"
            || opt_key == "raft_expansion"
            || opt_key == "raft_first_layer_density"
            || opt_key == "raft_first_layer_expansion"
            || opt_key == "bridge_no_support"
            || opt_key == "max_bridge_length"
            || opt_key == "initial_layer_line_width"
            || opt_key == "tree_support_auto_brim"
            || opt_key == "tree_support_brim_width"
            || opt_key == "tree_support_top_rate"
            || opt_key == "tree_support_branch_distance"
            || opt_key == "tree_support_branch_distance_organic"
            || opt_key == "tree_support_tip_diameter"
            || opt_key == "tree_support_branch_diameter"
            || opt_key == "tree_support_branch_diameter_organic"
            || opt_key == "tree_support_branch_diameter_angle"
            || opt_key == "tree_support_branch_angle"
            || opt_key == "tree_support_branch_angle_organic"
            || opt_key == "tree_support_angle_slow"
            || opt_key == "tree_support_wall_count") {
            steps.emplace_back(posSupportMaterial);
        } else if (opt_key == "range_spiral_mode") {
            steps.emplace_back(posSlice);
        } else if (
               opt_key == "bottom_shell_layers"
            || opt_key == "top_shell_layers"
            || opt_key == "top_color_penetration_layers"
            || opt_key == "bottom_color_penetration_layers") {

            steps.emplace_back(posSlice);
#if (0)
            const auto *old_shell_layers = old_config.option<ConfigOptionInt>(opt_key);
            const auto *new_shell_layers = new_config.option<ConfigOptionInt>(opt_key);
            assert(old_shell_layers && new_shell_layers);

            bool value_changed = (old_shell_layers->value == 0 && new_shell_layers->value > 0) ||
                                 (old_shell_layers->value > 0 && new_shell_layers->value == 0);

            if (value_changed && this->object_extruders().size() > 1) {
                steps.emplace_back(posSlice);
            }
            else if (m_print->config().spiral_mode && opt_key == "bottom_shell_layers") {
                // Changing the number of bottom layers when a spiral vase is enabled requires re-slicing the object again.
                // Otherwise, holes in the bottom layers could be filled, as is reported in GH #5528.
                steps.emplace_back(posSlice);
            }
#endif
        } else if (
               opt_key == "interface_shells"
            || opt_key == "infill_multiline"
            || opt_key == "infill_combination"
            || opt_key == "infill_combination_max_layer_height"
            || opt_key == "bottom_shell_thickness"
            || opt_key == "top_shell_thickness"
            || opt_key == "top_surface_expansion_margin"
            || opt_key == "top_surface_expansion_direction"
            || opt_key == "bottom_surface_expansion"
            || opt_key == "bottom_surface_expansion_margin"
            || opt_key == "bottom_surface_expansion_direction"
            || opt_key == "minimum_sparse_infill_area"
            || opt_key == "sparse_infill_filament_id"
            || opt_key == "internal_solid_filament_id"
            || opt_key == "top_surface_filament_id"
            || opt_key == "bottom_surface_filament_id"
            || opt_key == "sparse_infill_line_width"
            || opt_key == "skin_infill_line_width"
            || opt_key == "skeleton_infill_line_width"
            || opt_key == "infill_direction"
            || opt_key == "solid_infill_direction"
            || opt_key == "top_layer_direction"
            || opt_key == "bottom_layer_direction"
            || opt_key == "align_infill_direction_to_model" 
            || opt_key == "extra_solid_infills"
            || opt_key == "ensure_vertical_shell_thickness"
            || opt_key == "bridge_angle"
            || opt_key == "internal_bridge_angle" // ORCA: Internal bridge angle override
            || opt_key == "relative_bridge_angle" // ORCA: Relative bridge angle
            //BBS
            || opt_key == "bridge_density"
            || opt_key == "internal_bridge_density") {
            steps.emplace_back(posPrepareInfill);
        } else if (
               opt_key == "top_surface_pattern"
            || opt_key == "bottom_surface_pattern"
            || opt_key == "top_surface_fill_order"
            || opt_key == "bottom_surface_fill_order"
            || opt_key == "top_surface_global_fill"
            || opt_key == "bottom_surface_global_fill"
            || opt_key == "internal_solid_infill_pattern"
            || opt_key == "bridge_pattern"
            || opt_key == "cantilever_bridge_pattern"
            || opt_key == "bridge_fill_order"
            || opt_key == "bridge_global_fill"
            || opt_key == "thick_wave_bridges"
            || opt_key == "external_fill_link_max_length"
            || opt_key == "infill_anchor"
            || opt_key == "infill_anchor_max"
            || opt_key == "top_surface_line_width"
            || opt_key == "bottom_surface_density"
            || opt_key == "initial_layer_line_width"
            || opt_key == "initial_layer_infill_line_width"
            || opt_key == "small_area_infill_flow_compensation"
            || opt_key == "lateral_lattice_angle_1"
            || opt_key == "lateral_lattice_angle_2"
            || opt_key == "infill_overhang_angle"
            || opt_key == "sparse_infill_strategy"
            // Orca: regions differing in it no longer share a sparse infill fill.
            || opt_key == "sparse_infill_flow_ratio") {
            steps.emplace_back(posInfill);
        } else if (opt_key == "sparse_infill_pattern"
                   || opt_key == "adaptive_infill_mode"
                   || opt_key == "adaptive_infill_interior_density"
                   || opt_key == "adaptive_infill_gradient"
                   // Orca: Body centering now also determines bridge anchors during preparation.
                   // Invalidating preparation also invalidates infill, including top/bottom surfaces.
                   || opt_key == "center_of_surface_pattern"
                   || opt_key == "separated_infills"
                   || opt_key == "sparse_infill_smooth_factor"
                   || opt_key == "symmetric_infill_y_axis"
                   || opt_key == "infill_shift_step"
                   || opt_key == "sparse_infill_rotate_template"
                   || opt_key == "solid_infill_rotate_template"
                   || opt_key == "lightning_overhang_angle"
                   || opt_key == "lightning_prune_angle"
                   || opt_key == "lightning_straightening_angle"
                   || opt_key == "skeleton_infill_density"
                   || opt_key == "skin_infill_density"
                   || opt_key == "infill_lock_depth"
                   || opt_key == "skin_infill_depth") {
            steps.emplace_back(posPrepareInfill);
        } else if (opt_key == "sparse_infill_density") {
            // One likely wants to reslice only when switching between zero infill to simulate boolean difference (subtracting volumes),
            // normal infill and 100% (solid) infill.
            const auto *old_density = old_config.option<ConfigOptionPercent>(opt_key);
            const auto *new_density = new_config.option<ConfigOptionPercent>(opt_key);
            assert(old_density && new_density);
            //FIXME Vojtech is not quite sure about the 100% here, maybe it is not needed.
            if (is_approx(old_density->value, 0.) || is_approx(old_density->value, 100.) ||
                is_approx(new_density->value, 0.) || is_approx(new_density->value, 100.))
                steps.emplace_back(posPerimeters);
            steps.emplace_back(posPrepareInfill);
        } else if (opt_key == "top_surface_density") {
            // ORCA: 0% means no top solid fill, which switches off both the top surface expansion and the wall
            // removal over top surfaces. Only crossing zero matters; posPerimeters cascades to posPrepareInfill.
            const auto *old_density = old_config.option<ConfigOptionPercent>(opt_key);
            const auto *new_density = new_config.option<ConfigOptionPercent>(opt_key);
            assert(old_density && new_density);
            if (is_approx(old_density->value, 0.) || is_approx(new_density->value, 0.))
                steps.emplace_back(posPerimeters);
            steps.emplace_back(posInfill);
        } else if (opt_key == "top_surface_expansion") {
            // ORCA: without the expansion the top fill never reaches the space freed by only_one_wall_top, so the
            // walls over top surfaces are kept. Only crossing zero matters; posPerimeters cascades to posPrepareInfill.
            const auto *old_expansion = old_config.option<ConfigOptionFloat>(opt_key);
            const auto *new_expansion = new_config.option<ConfigOptionFloat>(opt_key);
            assert(old_expansion && new_expansion);
            if (old_expansion->value <= 0. || new_expansion->value <= 0.)
                steps.emplace_back(posPerimeters);
            steps.emplace_back(posPrepareInfill);
        } else if (opt_key == "internal_solid_infill_line_width") {
            // This value is used for calculating perimeter - infill overlap, thus perimeters need to be recalculated.
            steps.emplace_back(posPerimeters);
            steps.emplace_back(posPrepareInfill);
        } else if (
               opt_key == "outer_wall_line_width"
            || opt_key == "outer_wall_filament_id"
            || opt_key == "inner_wall_filament_id"
            || opt_key == "fuzzy_skin"
            || opt_key == "fuzzy_skin_thickness"
            || opt_key == "fuzzy_skin_point_distance"
            || opt_key == "fuzzy_skin_first_layer"
            || opt_key == "fuzzy_skin_mode"
            || opt_key == "fuzzy_skin_noise_type"
            || opt_key == "fuzzy_skin_scale"
            || opt_key == "fuzzy_skin_octaves"
            || opt_key == "fuzzy_skin_persistence"
            || opt_key == "detect_overhang_wall"
            || opt_key == "unsupported_wall_last"
            || opt_key == "overhang_reverse"
            || opt_key == "overhang_reverse_internal_only"
            || opt_key == "overhang_reverse_threshold"
            || opt_key == "wall_direction"
            || opt_key == "enable_overhang_speed"
            || opt_key == "detect_thin_wall"
            || opt_key == "precise_outer_wall") {
            steps.emplace_back(posPerimeters);
            steps.emplace_back(posSupportMaterial);
        } else if (opt_key == "bridge_flow" || opt_key == "internal_bridge_flow") {
            steps.emplace_back(posPerimeters);
            steps.emplace_back(posInfill);
            steps.emplace_back(posSupportMaterial);
        } else if (
                opt_key == "wall_generator"
            || opt_key == "wall_transition_length"
            || opt_key == "wall_transition_filter_deviation"
            || opt_key == "wall_transition_angle"
            || opt_key == "wall_distribution_count"
            || opt_key == "wall_maximum_resolution"
            || opt_key == "wall_maximum_deviation"
            || opt_key == "min_feature_size"
            || opt_key == "min_length_factor"
            || opt_key == "min_bead_width") {
            steps.emplace_back(posSlice);
        } else if (
               opt_key == "seam_position"
            || opt_key == "seam_slope_type"
            || opt_key == "seam_slope_conditional"
            || opt_key == "scarf_angle_threshold"
            || opt_key == "scarf_overhang_threshold"
            || opt_key == "scarf_joint_speed"
            || opt_key == "seam_slope_start_height"
            || opt_key == "seam_slope_entire_loop"
            || opt_key == "seam_slope_min_length"
            || opt_key == "seam_slope_steps"
            || opt_key == "seam_slope_inner_walls"
            || opt_key == "support_speed"
            || opt_key == "support_interface_speed"
            || opt_key == "overhang_1_4_speed"
            || opt_key == "overhang_2_4_speed"
            || opt_key == "overhang_3_4_speed"
            || opt_key == "overhang_4_4_speed"
            || opt_key == "bridge_speed"
            || opt_key == "internal_bridge_speed"
            || opt_key == "wave_bridge_speed"
            || opt_key == "support_interface_volumetric_flow"
            || opt_key == "bridge_volumetric_flow"
            || opt_key == "internal_bridge_volumetric_flow"
            || opt_key == "outer_wall_speed"
            || opt_key == "small_perimeter_speed"
            || opt_key == "small_perimeter_threshold"
            || opt_key == "small_support_perimeter_speed"
            || opt_key == "small_support_perimeter_threshold"
            || opt_key == "sparse_infill_speed"
            || opt_key == "inner_wall_speed"
            || opt_key == "internal_solid_infill_speed"
            || opt_key == "top_surface_speed"
            || opt_key == "bed_mesh_min"
            || opt_key == "bed_mesh_max"
            || opt_key == "adaptive_bed_mesh_margin"
            || opt_key == "bed_mesh_probe_distance"
            || opt_key == "print_flow_ratio"
            || opt_key == "first_layer_flow_ratio"
            || opt_key == "top_solid_infill_flow_ratio"
            || opt_key == "bottom_solid_infill_flow_ratio"
            || opt_key == "outer_wall_flow_ratio"
            || opt_key == "inner_wall_flow_ratio"
            || opt_key == "overhang_flow_ratio"
            || opt_key == "internal_solid_infill_flow_ratio"
            || opt_key == "gap_fill_flow_ratio"
            || opt_key == "support_flow_ratio"
            || opt_key == "support_interface_flow_ratio"
            || opt_key == "brim_flow_ratio"
            || opt_key == "filament_flow_ratio"
            || opt_key == "scarf_joint_flow_ratio"
            || opt_key == "wipe_inward"
            || opt_key == "wipe_inward_distance"
            || opt_key == "retract_after_outer_wall"
            || opt_key == "spiral_starting_flow_ratio"
            || opt_key == "spiral_finishing_flow_ratio"
            || opt_key == "range_spiral_mode_smooth"
            || opt_key == "range_spiral_max_xy_smoothing"
            || opt_key == "range_spiral_starting_flow_ratio"
            || opt_key == "range_spiral_finishing_flow_ratio") {
            invalidated |= m_print->invalidate_step(psGCodeExport);
        } else if (opt_key == "brim_filament_id") {
            // The belt brim is built with the supports and takes its line width from the brim filament's nozzle.
            if (m_print->config().belt_printer.value)
                steps.emplace_back(posSupportMaterial);
            else
                invalidated |= m_print->invalidate_steps({ psSkirtBrim, psWipeTower, psGCodeExport });
        } else if (
               opt_key == "flush_into_infill"
            || opt_key == "flush_into_objects"
            || opt_key == "flush_into_support"
            || opt_key == "belt_purge_tower_object") {
            invalidated |= m_print->invalidate_step(psWipeTower);
            invalidated |= m_print->invalidate_step(psGCodeExport);
        } else {
            // for legacy, if we can't handle this option let's invalidate all steps
            this->invalidate_all_steps();
            invalidated = true;
        }
    }

    sort_remove_duplicates(steps);
    for (PrintObjectStep step : steps)
        invalidated |= this->invalidate_step(step);
    return invalidated;
}

bool PrintObject::supports_depend_on_walls() const
{
    const bool leaves_out_bridges = is_tree(m_config.support_type.value) ? m_config.max_bridge_length.value > 0. :
                                                                           m_config.bridge_no_support.value;
    return this->has_support() && (leaves_out_bridges || m_config.thick_bridges.value);
}

bool PrintObject::invalidate_step(PrintObjectStep step)
{
	bool invalidated = Inherited::invalidate_step(step);

    // propagate to dependent steps
    if (step == posPerimeters) {
		invalidated |= this->invalidate_steps({ posPrepareInfill, posInfill, posIroning, posContouring, posSimplifyPath, posSimplifyInfill });
        invalidated |= m_print->invalidate_steps({ psSkirtBrim });
        if (this->supports_depend_on_walls())
            invalidated |= this->invalidate_step(posSupportMaterial);
    } else if (step == posPrepareInfill) {
        invalidated |= this->invalidate_steps({ posInfill, posIroning, posContouring, posSimplifyPath, posSimplifyInfill });
    } else if (step == posInfill) {
        invalidated |= this->invalidate_steps({ posIroning, posContouring, posSimplifyInfill });
        invalidated |= m_print->invalidate_steps({ psSkirtBrim });
    } else if (step == posSlice) {
        // posSimplifySupportPath is listed with posSupportMaterial: invalidate_steps() does not
        // propagate, so without it a re-slice regenerated the supports but kept the step done,
        // and the new support paths were exported unsimplified, unlike a fresh slice.
		// posDetectOverhangsForLift reads the layers' overhang regions, which a re-slice
		// starts over empty: without it here the step stayed done and the lift logic in
		// GCode::needs_retraction() had no overhangs to test against until something else
		// invalidated it.
		invalidated |= this->invalidate_steps({ posPerimeters, posPrepareInfill, posInfill, posIroning, posContouring, posSupportMaterial, posSimplifyPath, posSimplifyInfill, posSimplifySupportPath, posDetectOverhangsForLift });
        invalidated |= m_print->invalidate_steps({ psSkirtBrim });
        m_slicing_params.valid = false;
        // The exact belt_floor_z_shift is recomputed when slice() runs again.
        m_belt_floor_z_shift_cache_valid = false;
    } else if (step == posSupportMaterial) {
        // The supports clear the overhangs of posDetectOverhangsForLift and may leave their own.
        invalidated |= this->invalidate_steps({ posSimplifySupportPath, posDetectOverhangsForLift });
        invalidated |= m_print->invalidate_steps({ psSkirtBrim });
        // SlicingParameters depend on support config (enable_support /
        // raft_layers / enforce_support_layers feed min/max layer height in
        // Slicing.cpp), so invalidate them here.  The vertex-scan
        // belt_floor_z_shift is preserved via m_belt_floor_z_shift_cached.
        m_slicing_params.valid = false;
    }

    // Wipe tower depends on the ordering of extruders, which in turn depends on everything.
    // It also decides about what the flush_into_infill / wipe_into_object / flush_into_support features will do,
    // and that too depends on many of the settings.
    invalidated |= m_print->invalidate_step(psWipeTower);
    // Invalidate G-code export in any case.
    invalidated |= m_print->invalidate_step(psGCodeExport);
    return invalidated;
}

bool PrintObject::invalidate_all_steps()
{
	// First call the "invalidate" functions, which may cancel background processing.
    const bool inherited_invalidated = Inherited::invalidate_all_steps();
    const bool print_invalidated     = m_print->invalidate_all_steps();
    bool result = inherited_invalidated || print_invalidated;
	// Then reset some of the depending values.
	m_slicing_params.valid = false;
	m_belt_floor_z_shift_cache_valid = false;
	return result;
}

// ORCA: the area top_surface_expansion or bottom_surface_expansion adds to `surfaces`, by `distance` in `direction`.
// Each island of `slices` is grown and clipped separately, inside the island less its walls (`wall_band`) and `margin`:
// growing one island's surface across a gap into another - which may have no such surface at all, leaving a partially
// filled layer - is never allowed. An island whose surface is nowhere wider than `min_width` is left alone.
static ExPolygons expand_surfaces_by_island(const ExPolygons &surfaces, const ExPolygons &slices, double distance, double wall_band,
                                            double margin, float min_width, TopSurfaceExpansionDirection direction)
{
    ExPolygons grown;
    for (const ExPolygon &island : union_ex(slices)) {
        // The infill only exists inside the perimeters, so seed and measure from the infill region (the island minus
        // the wall band), not the raw slice: a section whose exposed surface is just the walls themselves is then
        // skipped instead of being flooded inward. Clip the layer's surfaces to the island first, to keep the boolean
        // ops proportional to the island.
        const ExPolygons infill_region  = wall_band > 0. ? offset_ex(island, -float(wall_band)) : ExPolygons{ island };
        const ExPolygons island_surface = intersection_ex(
            ClipperUtils::clip_clipper_polygons_with_subject_bbox(surfaces, get_extents(island).inflated(SCALED_EPSILON)),
            infill_region);
        if (opening_ex(island_surface, min_width).empty())
            continue; // no real surface infill in this section - never expand into it

        // Grow, then keep only what the configured direction allows, using the surface's own filled outline (same
        // outer edge, holes closed) to tell the two apart.
        ExPolygons expanded = offset_ex(island_surface, float(distance), jtMiter, 2.);
        if (direction != TopSurfaceExpansionDirection::InwardAndOutward) {
            ExPolygons outline;
            outline.reserve(island_surface.size());
            for (const ExPolygon &ex : island_surface)
                outline.emplace_back(ex.contour);
            outline = union_ex(outline);
            expanded = direction == TopSurfaceExpansionDirection::Inward ?
                intersection_ex(expanded, outline) :                  // only growth into the holes
                diff_ex(expanded, diff_ex(outline, island_surface));  // only growth past the outer edge
        }
        // hold the expansion clear of the walls by the configured margin
        const ExPolygons allowed = margin > 0. ? offset_ex(infill_region, -float(margin)) : infill_region;
        append(grown, intersection_ex(expanded, allowed));
    }
    return grown;
}

// This function analyzes slices of a region (SurfaceCollection slices).
// Each region slice (instance of Surface) is analyzed, whether it is supported or whether it is the top surface.
// Initially all slices are of type stInternal.
// Slices are compared against the top / bottom slices and regions and classified to the following groups:
// stTop          - Part of a region, which is not covered by any upper layer. This surface will be filled with a top solid infill.
// stBottomBridge - Part of a region, which is not fully supported, but it hangs in the air, or it hangs losely on a support or a raft.
// stBottom       - Part of a region, which is not supported by the same region, but it is supported either by another region, or by a soluble interface layer.
// stInternal     - Part of a region, which is supported by the same region type.
// If a part of a region is of stBottom and stTop, the stBottom wins.
void PrintObject::detect_surfaces_type()
{
    BOOST_LOG_TRIVIAL(info) << "Detecting solid surfaces..." << log_memory_info();

    // Interface shells: the intersecting parts are treated as self standing objects supporting each other.
    // Each of the objects will have a full number of top / bottom layers, even if these top / bottom layers
    // are completely hidden inside a collective body of intersecting parts.
    // This is useful if one of the parts is to be dissolved, or if it is transparent and the internal shells
    // should be visible.
    bool spiral_mode      = this->print()->config().spiral_mode.value;
    const bool any_spiral_mode = m_print->has_spiral_mode();
    bool interface_shells = ! spiral_mode && m_config.interface_shells.value;
    size_t num_layers     = spiral_mode ? std::min(size_t(this->printing_region(0).config().bottom_shell_layers), m_layers.size()) : m_layers.size();

    // The regions of a layer do not see each other here, and a layer cut through a fine relief takes far longer than the
    // others, so the regions run next to each other instead of one after another, each still over all layers.
    tbb::parallel_for(size_t(0), this->num_printing_regions(), [&](size_t region_id) {
        BOOST_LOG_TRIVIAL(debug) << "Detecting solid surfaces for region " << region_id << " in parallel - start";
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
        for (Layer *layer : m_layers)
            layer->m_regions[region_id]->export_region_fill_surfaces_to_svg_debug("1_detect_surfaces_type-initial");
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

        // If interface shells are allowed, the region->surfaces cannot be overwritten as they may be used by other threads.
        // Cache the result of the following parallel_loop.
        std::vector<Surfaces> surfaces_new;
        if (interface_shells)
            surfaces_new.assign(num_layers, Surfaces());

        tbb::parallel_for(
            tbb::blocked_range<size_t>(0,
            	spiral_mode ?
            		// In spiral vase mode, reserve the last layer for the top surface if more than 1 layer is planned for the vase bottom.
            		((num_layers > 1) ? num_layers - 1 : num_layers) :
            		// In non-spiral vase mode, go over all layers.
            		m_layers.size()),
            [this, region_id, interface_shells, &surfaces_new, spiral_mode, any_spiral_mode](const tbb::blocked_range<size_t>& range) {
                // If we have soluble support material, don't bridge. The overhang will be squished against a soluble layer separating
                // the support from the print.
                // BBS: the above logic only applys for normal(auto) support. Complete logic:
                // 1. has support, top z distance=0 (soluble material), auto support
                // 2. for normal(auto), bridge_no_support is off
                // 3. for tree(auto), interface top layers=0, max bridge length=0, support_critical_regions_only=false (only in this way the bridge is fully supported)
                bool bottom_is_fully_supported = this->has_support() && m_config.support_top_z_distance.value == 0 && is_auto(m_config.support_type.value);
                if (m_config.support_type.value == stNormalAuto)
                    bottom_is_fully_supported &= !m_config.bridge_no_support.value;
                else if (m_config.support_type.value == stTreeAuto) {
                    bottom_is_fully_supported &= (m_config.support_interface_top_layers.value > 0 && m_config.max_bridge_length.value == 0 && m_config.support_critical_regions_only.value==false);
                }
                SurfaceType surface_type_bottom_other = bottom_is_fully_supported ? stBottom : stBottomBridge;
                for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++ idx_layer) {
                    m_print->throw_if_canceled();
                    // BOOST_LOG_TRIVIAL(trace) << "Detecting solid surfaces for region " << region_id << " and layer " << layer->print_z;
                    Layer       *layer  = m_layers[idx_layer];
                    LayerRegion *layerm = layer->m_regions[region_id];
                    if (!spiral_mode && layerm->is_spiral_vase_active()) {
                        ExPolygons spiral_surfaces = to_expolygons(layerm->slices.surfaces);
                        Surfaces &surfaces_out = interface_shells ? surfaces_new[idx_layer] : layerm->slices.surfaces;
                        surfaces_out.clear();
                        surfaces_append(surfaces_out, std::move(spiral_surfaces), stInternal);
                        continue;
                    }
                    // comparison happens against the *full* slices (considering all regions)
                    // unless internal shells are requested
                    Layer       *upper_layer = (idx_layer + 1 < this->layer_count()) ? m_layers[idx_layer + 1] : nullptr;
                    Layer       *lower_layer = (idx_layer > 0) ? m_layers[idx_layer - 1] : nullptr;
                    // Transition into a spiral-vase zone: force the last non-spiral layer to be treated
                    // as top, so infill below the spiral band gets capped by solid layers.
                    if (!spiral_mode && any_spiral_mode && upper_layer != nullptr && !layerm->is_spiral_vase_active()) {
                        // Height-range overrides may create a different PrintRegion for the
                        // spiral band, so the upper spiral region is not guaranteed to have
                        // the same region_id as the normal region below it.
                        if (upper_layer->any_spiral_vase_active())
                            upper_layer = nullptr;
                    }
                    // Transition out of a spiral-vase zone: force the first non-spiral layer above
                    // to be treated as bottom, so infill above the spiral band gets floor shells.
                    // The slice outline matches the spiral layer below, so geometric bottom detection fails.
                    if (!spiral_mode && any_spiral_mode && lower_layer != nullptr && !layerm->is_spiral_vase_active()) {
                        if (lower_layer->any_spiral_vase_active())
                            lower_layer = nullptr;
                    }
                    // collapse very narrow parts (using the safety offset in the diff is not enough)
                    const float offset = layerm->flow(frExternalPerimeter).scaled_width() / 10.f;

                    ExPolygons     layerm_slices_surfaces = to_expolygons(layerm->slices.surfaces);
                    // no_perimeter_full_bridge allow to put bridges where there are nothing, hence adding area to slice, that's why we need to start from the result of PerimeterGenerator.
                    if (layerm->region().config().counterbore_hole_bridging.value == chbFilled) {
                        layerm_slices_surfaces = union_ex(layerm_slices_surfaces, to_expolygons(layerm->fill_surfaces.surfaces));
                    }

                    // find top surfaces (difference between current surfaces
                    // of current layer and upper one)
                    Surfaces top;
                    if (upper_layer) {
                        ExPolygons upper_slices = interface_shells ?
                            diff_ex(layerm_slices_surfaces, upper_layer->m_regions[region_id]->slices.surfaces, ApplySafetyOffset::Yes) :
                            diff_ex_by_piece(layerm_slices_surfaces, to_polygons(upper_layer->lslices), ApplySafetyOffset::Yes);
                        surfaces_append(top, opening_ex(upper_slices, offset), stTop);
                    } else {
                        // if no upper layer, all surfaces of this one are solid
                        // we clone surfaces because we're going to clear the slices collection
                        top = layerm->slices.surfaces;
                        for (Surface &surface : top)
                            surface.surface_type = stTop;
                    }

                    // Find bottom surfaces (difference between current surfaces of current layer and lower one).
                    Surfaces bottom;
                    if (lower_layer) {
#if 0
                        //FIXME Why is this branch failing t\multi.t ?
                        Polygons lower_slices = interface_shells ?
                            to_polygons(lower_layer->get_region(region_id)->slices.surfaces) :
                            to_polygons(lower_layer->slices);
                        surfaces_append(bottom,
                            opening_ex(diff(layerm_slices_surfaces, lower_slices, true), offset),
                            surface_type_bottom_other);
#else
                        // Any surface lying on the void is a true bottom bridge (an overhang)
                        surfaces_append(
                            bottom,
                            opening_ex(
                                diff_ex_by_piece(layerm_slices_surfaces, to_polygons(lower_layer->lslices), ApplySafetyOffset::Yes),
                                offset),
                            surface_type_bottom_other);
                        // if user requested internal shells, we need to identify surfaces
                        // lying on other slices not belonging to this region
                        if (interface_shells) {
                            // non-bridging bottom surfaces: any part of this layer lying
                            // on something else, excluding those lying on our own region
                            surfaces_append(
                                bottom,
                                opening_ex(
                                    diff_ex(
                                        intersection(layerm_slices_surfaces, lower_layer->lslices), // supported
                                        lower_layer->m_regions[region_id]->slices.surfaces,
                                        ApplySafetyOffset::Yes),
                                    offset),
                                stBottom);
                        }
#endif
                    } else {
                        // if no lower layer, all surfaces of this one are solid
                        // we clone surfaces because we're going to clear the slices collection
                        bottom = layerm->slices.surfaces;
                        for (Surface &surface : bottom)
                            surface.surface_type = stBottom;
                    }

                    // now, if the object contained a thin membrane, we could have overlapping bottom
                    // and top surfaces; let's do an intersection to discover them and consider them
                    // as bottom surfaces (to allow for bridge detection)
                    if (! top.empty() && ! bottom.empty()) {
                        const auto cracks = intersection_ex_by_piece(to_expolygons(top), to_polygons(bottom));
                        if (!cracks.empty()) {
                            if (lower_layer) { // Only detect small cracks for non-first layer, because first layer should always be bottom
                                const float small_crack_threshold = -layerm->flow(frExternalPerimeter).scaled_width() * 1.5;
                                
                                // Only the bottom surfaces near a crack can take part: one that contains it must contain its box,
                                // and one whose box misses the grown crack is left unchanged by removing it. A layer cut through
                                // a fine relief has thousands of both, which made this loop quadratic.
                                for (const auto& crack : cracks) {
                                    if (offset_ex(crack, small_crack_threshold).empty()) {
                                        // For small cracks, if it's part of a large bottom surface, then it should be added to bottom as well
                                        const BoundingBox crack_bbox = get_extents(crack);
                                        if (std::any_of(bottom.begin(), bottom.end(), [&crack, &crack_bbox, small_crack_threshold](const Surface& s) {
                                                const auto& se = s.expolygon;
                                                return get_extents(se).inflated(SCALED_EPSILON).contains(crack_bbox)
                                                    && diff_ex(crack, se, ApplySafetyOffset::Yes).empty()
                                                    && se.area() > crack.area() * 2
                                                    && !offset_ex(diff_ex(se, crack), small_crack_threshold).empty();
                                        })) continue;

                                        // Crack too small, leave it as part of the top surface, remove it from bottom surfaces
                                        const ExPolygons  grown_crack = offset_ex(crack, -small_crack_threshold);
                                        const BoundingBox grown_bbox  = get_extents(grown_crack);
                                        Surfaces bot_tmp;
                                        for (auto& b : bottom) {
                                            if (get_extents(b.expolygon).overlap(grown_bbox))
                                                surfaces_append(bot_tmp, diff_ex(b.expolygon, grown_crack), b.surface_type);
                                            else
                                                bot_tmp.emplace_back(std::move(b));
                                        }
                                        bottom = std::move(bot_tmp);
                                    }
                                }
                            }

                            ExPolygons top_expolygons = to_expolygons(std::move(top));
                            top.clear();
                            surfaces_append(top, diff_ex_by_piece(top_expolygons, to_polygons(bottom)), stTop);
                        }
                    }

                    const PrintRegionConfig &region_config = layerm->region().config();
                    // Walls are laid out on spacing, not width; and the one-wall options leave a single wall over the
                    // surfaces they act on, which is exactly the situation handled by the expansions below.
                    auto wall_band_of = [layerm, &region_config](bool only_one_wall) {
                        const int wall_loops = only_one_wall ? std::min(region_config.wall_loops.value, 1) : region_config.wall_loops.value;
                        return wall_loops <= 0 ? 0. :
                            double(layerm->flow(frExternalPerimeter).scaled_width()) +
                            double(layerm->flow(frPerimeter).scaled_spacing()) * double(wall_loops - 1);
                    };

                    // ORCA: Grow the bottom surfaces above the first layer by bottom_surface_expansion, so the bottom or
                    // bridge infill runs across the parts a bottom surface rests on. A piece no wider than ~2 infill lines,
                    // as an overhanging slope leaves on each layer, is not grown, and a top surface is never claimed.
                    const double bottom_expansion = region_config.bottom_surface_expansion.value;
                    if (bottom_expansion > 0. && lower_layer != nullptr && region_config.bottom_shell_layers.value > 0 && ! bottom.empty()) {
                        const float min_bottom = float(layerm->flow(frSolidInfill).scaled_width());
                        ExPolygons  claimed    = union_ex(to_expolygons(top), to_expolygons(bottom));
                        Surfaces    grown_bottom;
                        for (const SurfaceType type : { stBottomBridge, stBottom }) {
                            ExPolygons seeds;
                            for (const Surface &surface : bottom)
                                if (surface.surface_type == type && ! opening_ex(ExPolygons{ surface.expolygon }, min_bottom).empty())
                                    seeds.emplace_back(surface.expolygon);
                            if (seeds.empty())
                                continue;
                            ExPolygons grown = diff_ex(expand_surfaces_by_island(union_ex(seeds), layerm_slices_surfaces, scale_(bottom_expansion),
                                                                                 wall_band_of(region_config.only_one_wall_bottom.value),
                                                                                 scale_(region_config.bottom_surface_expansion_margin.value), min_bottom,
                                                                                 region_config.bottom_surface_expansion_direction.value),
                                                       claimed);
                            if (grown.empty())
                                continue;
                            claimed = union_ex(claimed, grown);
                            surfaces_append(grown_bottom, std::move(grown), type);
                        }
                        append(bottom, std::move(grown_bottom));
                    }

                    // ORCA: Grow the top surfaces by top_surface_expansion, so the top solid infill also covers the
                    // material left by features rising from the middle of a top surface (filling the holes and
                    // joining the tops, so the features rest on solid infill). The original top is unioned back in
                    // and bottom surfaces are never claimed, so this can only add area.
                    const double top_expansion = region_config.top_surface_expansion.value;
                    // Nothing to expand without a top fill: a 0% top surface density leaves the top layer with
                    // walls only, and zero top shell layers retypes it as internal in prepare_fill_surfaces().
                    if (top_expansion > 0. && region_config.top_shell_layers.value > 0 &&
                        region_config.top_surface_density.value > 0. && ! top.empty()) {
                        const ExPolygons T = union_ex(to_expolygons(top));
                        // minimum real top to act on: ignore anything thinner than ~2 top-infill lines
                        const ExPolygons grown = expand_surfaces_by_island(T, layerm_slices_surfaces, scale_(top_expansion),
                                                                           wall_band_of(region_config.only_one_wall_top.value),
                                                                           scale_(region_config.top_surface_expansion_margin.value),
                                                                           float(layerm->flow(frTopSolidInfill).scaled_width()),
                                                                           region_config.top_surface_expansion_direction.value);
                        ExPolygons new_top = diff_ex(union_ex(T, grown), to_expolygons(bottom));
                        top.clear();
                        surfaces_append(top, std::move(new_top), stTop);
                    }

        #ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    {
                        static int iRun = 0;
                        std::vector<std::pair<Slic3r::ExPolygons, SVG::ExPolygonAttributes>> expolygons_with_attributes;
                        expolygons_with_attributes.emplace_back(std::make_pair(union_ex(top),                           SVG::ExPolygonAttributes("green")));
                        expolygons_with_attributes.emplace_back(std::make_pair(union_ex(bottom),                        SVG::ExPolygonAttributes("brown")));
                        expolygons_with_attributes.emplace_back(std::make_pair(to_expolygons(layerm->slices.surfaces),  SVG::ExPolygonAttributes("black")));
                        SVG::export_expolygons(debug_out_path("1_detect_surfaces_type_%d_region%d-layer_%f.svg", iRun ++, region_id, layer->print_z).c_str(), expolygons_with_attributes);
                    }
        #endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

                    // save surfaces to layer
                    Surfaces &surfaces_out = interface_shells ? surfaces_new[idx_layer] : layerm->slices.surfaces;
                    Surfaces  surfaces_backup;
                    if (! interface_shells) {
                        surfaces_backup = std::move(surfaces_out);
                        surfaces_out.clear();
                    }
                    //const Surfaces &surfaces_prev = interface_shells ? layerm->slices.surfaces : surfaces_backup;
                    const ExPolygons& surfaces_prev_expolys = interface_shells ? layerm_slices_surfaces : to_expolygons(surfaces_backup);

                    // find internal surfaces (difference between top/bottom surfaces and others)
                    {
                        Polygons topbottom = to_polygons(top);
                        polygons_append(topbottom, to_polygons(bottom));
                        surfaces_append(surfaces_out, diff_ex_by_piece(surfaces_prev_expolys, topbottom), stInternal);
                    }

                    surfaces_append(surfaces_out, std::move(top));
                    surfaces_append(surfaces_out, std::move(bottom));

        //            Slic3r::debugf "  layer %d has %d bottom, %d top and %d internal surfaces\n",
        //                $layerm->layer->id, scalar(@bottom), scalar(@top), scalar(@internal) if $Slic3r::debug;

        #ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    layerm->export_region_slices_to_svg_debug("detect_surfaces_type-final");
        #endif /* SLIC3R_DEBUG_SLICE_PROCESSING */
                }
            }
        ); // for each layer of a region
        m_print->throw_if_canceled();

        if (interface_shells) {
            // Move surfaces_new to layerm->slices.surfaces
            for (size_t idx_layer = 0; idx_layer < num_layers; ++ idx_layer)
                m_layers[idx_layer]->m_regions[region_id]->slices.surfaces = std::move(surfaces_new[idx_layer]);
        }

        if (spiral_mode) {
        	if (num_layers > 1)
	        	// Turn the last bottom layer infill to a top infill, so it will be extruded with a proper pattern.
	        	m_layers[num_layers - 1]->m_regions[region_id]->slices.set_type(stTop);
	        for (size_t i = num_layers; i < m_layers.size(); ++ i)
	        	m_layers[i]->m_regions[region_id]->slices.set_type(stInternal);
        }
        
        // ==================================================================================================
        // === ORCA: Create a SECOND bridge layer above the first bridge layer. =============================
        // === ORCA: Surface is flagged as a new surface type called stInternalAfterExternalBridge ==================
        // === Algorithm only considers stInternal surfaces for re-classification, leaving stTop unaffected =
        // ==================================================================================================
        // Only iterate to the second-to-last layer, since we look at layer i+1.
        if( (this->config().enable_extra_bridge_layer.value == eblApplyToAll) || (this->config().enable_extra_bridge_layer.value == eblExternalBridgeOnly)){
            const size_t last = (m_layers.empty() ? 0 : m_layers.size() - 1);

            // ORCA: Two-phase split (collect-then-apply) to eliminate a data race in the
            // original single-phase parallel_for, where iteration `i` rewrote
            // m_layers[i+1]->slices.surfaces via std::move while iteration `i+1` (running
            // on an adjacent TBB block on another worker thread) was iterating that same
            // Surfaces vector as its bot_surfs. Splitting into a read-only collect pass
            // followed by a write-only apply pass removes the cross-iteration aliasing.
            //
            // Phase 1: read-only pass — collect each layer's stBottomBridge polygons into a
            // per-layer cache. No surfaces are mutated, so concurrent reads are safe.
            std::vector<Polygons> bridge_polys_per_layer(last);
            tbb::parallel_for(tbb::blocked_range<size_t>(0, last), [this, region_id, &bridge_polys_per_layer](const tbb::blocked_range<size_t> &range) {
                for (size_t i = range.begin(); i < range.end(); ++i) {
                    m_print->throw_if_canceled();
                    const Surfaces &bot_surfs = m_layers[i]->m_regions[region_id]->slices.surfaces;
                    for (const Surface &sbot : bot_surfs) {
                        if (sbot.surface_type == stBottomBridge) {
                            polygons_append(bridge_polys_per_layer[i], to_polygons(sbot));
                        }
                    }
                }
            });

            // Phase 2: write pass — each iteration mutates only m_layers[i+1]->slices.surfaces
            // and reads its bridge polygons from the precomputed cache. Different iterations
            // never share a write target, so there is no aliasing between worker threads.
            tbb::parallel_for( tbb::blocked_range<size_t>(0, last), [this, region_id, &bridge_polys_per_layer](const tbb::blocked_range<size_t> &range) {
                for (size_t i = range.begin(); i < range.end(); ++i) {
                    m_print->throw_if_canceled();

                    // Step 1 + 2: pull the precomputed bridge polygons for the current source layer.
                    const Polygons &polygons_bridge = bridge_polys_per_layer[i];

                    // Step 3: Early termination of loop if no meaningfull bridge found
                    // No bridge polygons found, continue to the next layer
                    if (polygons_bridge.empty())
                        continue;
                    
                    // Step 4: Bottom bridge polygons found - scan and create layer+1 bridge polygon
                    Surfaces &top_surfs = m_layers[i + 1]->m_regions[region_id]->slices.surfaces;
                    Surfaces new_surfaces;
                    new_surfaces.reserve(top_surfs.size());
                    
                    //filtering parameters here. Filter bridges that are less than 2x external walls and 2xN internal perimeters wide.
                    LayerRegion *layerm = m_layers[i]->m_regions[region_id];
                    int number_of_internal_walls = std::max(0, layerm->m_region->config().wall_loops - 1); // number of internal walls, clamped to a minimum of 0 as a safety precaution
                    float        offset_distance = layerm->flow(frExternalPerimeter).scaled_width() // shrink down by external perimeter width (effectively filtering out 2x external perimeters wide bridges)
                                                    + ((layerm->flow(frPerimeter).scaled_width()) * number_of_internal_walls); // shrink down by number of external walls * width of them, effectively filtering out 2x internal perimeter wide bridges
                    // The reason for doing the above filtering is that in pure bridges, the walls are always printed separately as overhang walls. Here we care about the bridge infill which is distinct and is the remainder
                    // of the bridge area minus the perimeter width on both sides of the bridge itself.
                    // This would also skip generation of very short dual bridge layers (that are shorter than N perimeters), but these are unecessary as the bridge distance is
                    // We could reduce this slightly to account for innacurcies in the clipping operation.
                    // TODO: Monitor GitHub issues to check whether second bridge layers are ommited where they should be generated. If yes, reduce the filtering distance

                    // ORCA: Same-layer-top guard.
                    //
                    // Collect every stTop polygon present at layer i+1 (this region) and
                    // expand it by the same `offset_distance` used by the bridge filter
                    // above. Note that `offset_distance` here is the full wall-band
                    // distance for the region (external wall width + all configured
                    // internal wall widths, i.e. external + (wall_loops - 1) × internal),
                    // not a single perimeter width. Any candidate second-bridge area that
                    // falls under this expanded mask will be subtracted out below.
                    //
                    // Why this exists: detect_surfaces_type() classifies a layer's "top"
                    // surfaces as the geometry that is not covered by the layer above. Those
                    // stTop regions often have small stInternal islands embedded in them.
                    // The pre-existing wall-band filter (shrink_ex/offset_ex by
                    // offset_distance) is supposed to throw those tiny islands away, but
                    // its result is sensitive to Clipper's floating-point order of
                    // operations: on macOS ARM the filter eats them, on Windows/Intel it
                    // doesn't. Visible bridges then show up scattered across the printed
                    // top surface.
                    //
                    // Expanding stTop by offset_distance and subtracting it from the
                    // overlap makes the decision platform-independent: an island fully
                    // surrounded by stTop disappears regardless of which Clipper happens
                    // to be doing the math, while large stInternal regions away from the
                    // top survive intact (the expansion only nibbles the wall-band depth
                    // inward).
                    //
                    // Keep ExPolygons throughout so that any holes inside an stTop surface
                    // are offset with the correct sign (positive offset shrinks holes /
                    // grows the solid region). Using Polygons + expand() would treat the
                    // contour and each hole as independent polygons and could distort the
                    // mask.
                    ExPolygons same_layer_top_expanded;
                    {
                        ExPolygons same_layer_top;
                        for (const Surface &s : top_surfs) {
                            if (s.surface_type == stTop)
                                same_layer_top.push_back(s.expolygon);
                        }
                        if (! same_layer_top.empty())
                            same_layer_top_expanded = offset_ex(same_layer_top, offset_distance);
                    }

                    // For each surface in the layer above
                    for (Surface &s_up : top_surfs) {
                        // Only reclassify stInternal polygons (i.e. what will become later solid and sparse infill)
                        // Leave the rest unaffected
                        if (s_up.surface_type != stInternal) {
                            new_surfaces.push_back(std::move(s_up)); // do not modify them
                            continue; // continue to the next surface
                        }
                        // Identify stInternal polygons that overlap with the bridging polygons on the layer underneath.
                        Polygons p_up = to_polygons(s_up);
                        ExPolygons overlap   = intersection_ex(p_up, polygons_bridge , ApplySafetyOffset::Yes);
                        // Filter out the resulting candidate bridges based on size. First perform a shrink operation...
                        // ...followed by an expand operation to bring them back to the original size (positive offset)
                        overlap = offset_ex(shrink_ex(overlap, offset_distance), offset_distance);

                        // ORCA: subtract the expanded same-layer stTop mask (see comment above
                        // the mask construction). Drops stInternal islands fully surrounded by
                        // stTop at i+1 without affecting bridges that lie away from the top.
                        if (! same_layer_top_expanded.empty() && ! overlap.empty())
                            overlap = diff_ex(overlap, same_layer_top_expanded, ApplySafetyOffset::Yes);

                        // Now subtract the filtered new bridge layer from the remaining internal surfaces to create the new internal surface
                        ExPolygons remainder = diff_ex(p_up, overlap, ApplySafetyOffset::Yes);
                        
                        // Remainder stays as stInternal
                        ExPolygons unified_remainder = union_safety_offset_ex(remainder);
                        for (auto &ex_remainder : unified_remainder) {
                            Surface s(stInternal, ex_remainder);
                            new_surfaces.push_back(std::move(s));
                        }
                        // Overlap portion becomes the new polygon type - stInternalAfterExternalBridge
                        ExPolygons unified_overlap = union_safety_offset_ex(overlap);
                        for (auto &ex_overlap : unified_overlap) {
                            Surface s(stInternalAfterExternalBridge, ex_overlap);
                            new_surfaces.push_back(std::move(s));
                        }
                    }
                    top_surfs = std::move(new_surfaces);
                }
            }
            );
        }
        // ==============================================================================================================
        // === ORCA: End of second external bridge layer changes  =======================================================
        // ==============================================================================================================
        
    }); // for each this->print->region_count

    // ==============================================================================================================
    // === ORCA: Interim workaround - for now the new stInternalAfterExternalBridge surfaace is re-classified  ==============
    // === back to a bottom bridge. As a starting point, this improves bridging reliability as it extrudes ==========
    // === two external bridge layers. However, TODO: Implement a new surface type throughout the codebase ==========
    // ==============================================================================================================
    // Once all the regions have their second bridge layer, and before their slices are trimmed into fill surfaces below.
    if ((this->config().enable_extra_bridge_layer.value == eblApplyToAll) || (this->config().enable_extra_bridge_layer.value == eblExternalBridgeOnly)) {
        tbb::parallel_for(tbb::blocked_range<size_t>(0, m_layers.size()), [this](const tbb::blocked_range<size_t> &range) {
            for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++idx_layer)
                for (LayerRegion *layerm : m_layers[idx_layer]->regions())
                    for (Surface &s : layerm->slices.surfaces)
                        if (s.surface_type == stInternalAfterExternalBridge)
                            s.surface_type = stBottomBridge;
        });
        m_print->throw_if_canceled();
    }

    tbb::parallel_for(size_t(0), this->num_printing_regions(), [&](size_t region_id) {
        BOOST_LOG_TRIVIAL(debug) << "Detecting solid surfaces for region " << region_id << " - clipping in parallel - start";
        // Fill in layerm->fill_surfaces by trimming the layerm->slices by the cummulative layerm->fill_surfaces.
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, m_layers.size()),
            [this, region_id](const tbb::blocked_range<size_t>& range) {
                for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++ idx_layer) {
                    m_print->throw_if_canceled();
                    LayerRegion *layerm = m_layers[idx_layer]->m_regions[region_id];
                    layerm->slices_to_fill_surfaces_clipped();
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    layerm->export_region_fill_surfaces_to_svg_debug("1_detect_surfaces_type-final");
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */
                } // for each layer of a region
            });
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Detecting solid surfaces for region " << region_id << " - clipping in parallel - end";
    });

    // Mark the object to have the region slices classified (typed, which also means they are split based on whether they are supported, bridging, top layers etc.)
    m_typed_slices = true;
}

void PrintObject::process_external_surfaces()
{
    BOOST_LOG_TRIVIAL(info) << "Processing external surfaces..." << log_memory_info();

    // Cached surfaces covered by some extrusion, defining regions, over which the from the surfaces one layer higher are allowed to expand.
    std::vector<Polygons> surfaces_covered;
    // Is there any printing region, that has zero infill? If so, then we don't want the expansion to be performed over the complete voids, but only
    // over voids, which are supported by the layer below.
    bool 				  has_voids = false;
	for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id)
		if (this->printing_region(region_id).config().sparse_infill_density == 0) {
			has_voids = true;
			break;
		}
	if (has_voids && m_layers.size() > 1) {
	    // All but stInternal fill surfaces will get expanded and possibly trimmed.
	    std::vector<unsigned char> layer_expansions_and_voids(m_layers.size(), false);
	    for (size_t layer_idx = 1; layer_idx < m_layers.size(); ++ layer_idx) {
	    	const Layer *layer = m_layers[layer_idx];
	    	bool expansions = false;
	    	bool voids      = false;
	    	for (const LayerRegion *layerm : layer->regions()) {
	    		for (const Surface &surface : layerm->fill_surfaces.surfaces) {
	    			if (surface.surface_type == stInternal)
	    				voids = true;
	    			else
	    				expansions = true;
	    			if (voids && expansions) {
	    				layer_expansions_and_voids[layer_idx] = true;
	    				goto end;
	    			}
	    		}
	    	}
		end:;
		}
	    BOOST_LOG_TRIVIAL(debug) << "Collecting surfaces covered with extrusions in parallel - start";
	    surfaces_covered.resize(m_layers.size() - 1, Polygons());
    	auto unsupported_width = - float(scale_(0.3 * EXTERNAL_INFILL_MARGIN));
	    tbb::parallel_for(
	        tbb::blocked_range<size_t>(0, m_layers.size() - 1),
	        [this, &surfaces_covered, &layer_expansions_and_voids, unsupported_width](const tbb::blocked_range<size_t>& range) {
	            for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx)
	            	if (layer_expansions_and_voids[layer_idx + 1]) {
                        // Layer above is partially filled with solid infill (top, bottom, bridging...),
                        // while some sparse inill regions are empty (0% infill).
		                m_print->throw_if_canceled();
		                Polygons voids;
		                for (const LayerRegion *layerm : m_layers[layer_idx]->regions()) {
		                	if (layerm->region().config().sparse_infill_density.value == 0.)
		                		for (const Surface &surface : layerm->fill_surfaces.surfaces)
		                			// Shrink the holes, let the layer above expand slightly inside the unsupported areas.
		                			polygons_append(voids, offset(surface.expolygon, unsupported_width));
		                }
		                surfaces_covered[layer_idx] = diff(m_layers[layer_idx]->lslices, voids);
	            	}
	        }
	    );
	    m_print->throw_if_canceled();
	    BOOST_LOG_TRIVIAL(debug) << "Collecting surfaces covered with extrusions in parallel - end";
	}

    BOOST_LOG_TRIVIAL(debug) << "Processing external surfaces in parallel - start";
    // The regions of a layer only write their own fill surfaces here, and a layer cut through a fine relief takes far
    // longer than the others, so the regions run next to each other instead of one after another, each still over all
    // layers.
    tbb::parallel_for(size_t(0), this->num_printing_regions(), [this, &surfaces_covered](size_t region_id) {
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, m_layers.size()),
            [this, &surfaces_covered, region_id](const tbb::blocked_range<size_t>& range) {
                for (size_t layer_idx = range.begin(); layer_idx < range.end(); ++ layer_idx) {
                    m_print->throw_if_canceled();
                    // BOOST_LOG_TRIVIAL(trace) << "Processing external surface, layer" << m_layers[layer_idx]->print_z;
                    m_layers[layer_idx]->get_region(int(region_id))->process_external_surfaces(
                        // lower layer
                    	(layer_idx == 0) ? nullptr : m_layers[layer_idx - 1],
                        // lower layer polygons with density > 0%
                    	(layer_idx == 0 || surfaces_covered.empty() || surfaces_covered[layer_idx - 1].empty()) ? nullptr : &surfaces_covered[layer_idx - 1]);
                }
            }
        );
    });
    m_print->throw_if_canceled();
    BOOST_LOG_TRIVIAL(debug) << "Processing external surfaces in parallel - end";
}

struct EffectiveShellParameters
{
    int    layers;
    double thickness;
};

// Multi-diameter: fine-grid layers covered by one shell extrusion of this nozzle.
static int shell_band_size(const PrintObject &object, double nozzle_diameter, double base_layer_height)
{
    // A plate sliced for a single diameter already has its layers at that nozzle's band height.
    if (object.print()->single_diameter_layering_nozzle() > EPSILON)
        return 1;
    return int(adaptive_layer_band_size(
        nozzle_diameter, layer_grid_nozzle_diameter(object.print()->full_print_config()), base_layer_height));
}

// Shell layer count and thickness of a region. Multi-diameter mode takes both from the rule set of the nozzle
// printing the solid infill and counts the layers in that nozzle's bands. The preset values when the mode is off.
static EffectiveShellParameters effective_top_shell_parameters(
    const PrintObject &object, const PrintRegionConfig &config, double base_layer_height)
{
    EffectiveShellParameters out { config.top_shell_layers.value, config.top_shell_thickness.value };
    if (! object.print()->config().multi_nozzle_diameter_mode.value)
        return out;

    const double nozzle_diameter = nozzle_diameter_for_filament(
        object.print()->config(), (unsigned int) config.internal_solid_filament_id.value);
    out.layers = multi_nozzle_top_shell_layers(object.print()->full_print_config(), nozzle_diameter, out.layers);
    out.layers *= shell_band_size(object, nozzle_diameter, base_layer_height);
    out.thickness = multi_nozzle_top_shell_thickness(object.print()->full_print_config(), nozzle_diameter, out.thickness);
    return out;
}

static EffectiveShellParameters effective_bottom_shell_parameters(
    const PrintObject &object, const PrintRegionConfig &config, double base_layer_height)
{
    EffectiveShellParameters out { config.bottom_shell_layers.value, config.bottom_shell_thickness.value };
    if (! object.print()->config().multi_nozzle_diameter_mode.value)
        return out;

    const double nozzle_diameter = nozzle_diameter_for_filament(
        object.print()->config(), (unsigned int) config.internal_solid_filament_id.value);
    out.layers = multi_nozzle_bottom_shell_layers(object.print()->full_print_config(), nozzle_diameter, out.layers);
    out.layers *= shell_band_size(object, nozzle_diameter, base_layer_height);
    out.thickness = multi_nozzle_bottom_shell_thickness(object.print()->full_print_config(), nozzle_diameter, out.thickness);
    return out;
}

void PrintObject::discover_vertical_shells()
{
    PROFILE_FUNC();

    BOOST_LOG_TRIVIAL(info) << "Discovering vertical shells..." << log_memory_info();

    struct DiscoverVerticalShellsCacheEntry
    {
        // Collected polygons, offsetted
        Polygons    top_surfaces;
        Polygons    bottom_surfaces;
        Polygons    holes;
    };
    bool     spiral_mode      = this->print()->config().spiral_mode.value;
    const bool any_spiral_mode = m_print->has_spiral_mode();
    size_t   num_layers       = spiral_mode ? std::min(size_t(this->printing_region(0).config().bottom_shell_layers), m_layers.size()) : m_layers.size();
    std::vector<DiscoverVerticalShellsCacheEntry> cache_top_botom_regions(num_layers, DiscoverVerticalShellsCacheEntry());
    bool top_bottom_surfaces_all_regions = this->num_printing_regions() > 1 && ! m_config.interface_shells.value;
//    static constexpr const float top_bottom_expansion_coeff = 1.05f;
    // Just a tiny fraction of an infill extrusion width to merge neighbor regions reliably.
    static constexpr const float top_bottom_expansion_coeff = 0.05f;
    if (top_bottom_surfaces_all_regions) {
        // This is a multi-material print and interface_shells are disabled, meaning that the vertical shell thickness
        // is calculated over all materials.
        // Is the "ensure vertical wall thickness" applicable to any region?
        bool has_extra_layers = false;
        for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id) {
            const PrintRegionConfig &config = this->printing_region(region_id).config();
            if (config.ensure_vertical_shell_thickness.value == evstAll) {
                has_extra_layers = true;
                break;
            }
        }
        if (! has_extra_layers)
            // The "ensure vertical wall thickness" feature is not applicable to any of the regions. Quit.
            return;
        BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells in parallel - start : cache top / bottom";
        // One layer per task: on a layer cut through a fine relief the unions below take far longer than elsewhere, and a
        // few such layers next to each other must not end up in one task.
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, num_layers, 1),
            [this, &cache_top_botom_regions](const tbb::blocked_range<size_t>& range) {
                const std::initializer_list<SurfaceType> surfaces_bottom { stBottom, stBottomBridge };
                const size_t num_regions = this->num_printing_regions();
                for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++ idx_layer) {
                    m_print->throw_if_canceled();
                    const Layer                      &layer = *m_layers[idx_layer];
                    DiscoverVerticalShellsCacheEntry &cache = cache_top_botom_regions[idx_layer];
                    const auto top_bottom_expansion = [&layer](size_t region_id) {
                        return float(layer.m_regions[region_id]->flow(frSolidInfill).scaled_spacing()) * top_bottom_expansion_coeff;
                    };
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    static size_t debug_idx = 0;
                    ++ debug_idx;
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */
                    // The top surfaces, the bottom surfaces and the holes are independent of each other.
                    tbb::parallel_invoke(
                        [&]() {
                            for (size_t region_id = 0; region_id < num_regions; ++ region_id)
                                append(cache.top_surfaces, offset(layer.m_regions[region_id]->slices.filter_by_type(stTop), top_bottom_expansion(region_id)));
//                              append(cache.top_surfaces, offset(layerm.fill_surfaces.filter_by_type(stTop), top_bottom_expansion));
                            // Save some computing time by reducing the number of polygons.
                            cache.top_surfaces = union_(cache.top_surfaces);
                        },
                        [&]() {
                            for (size_t region_id = 0; region_id < num_regions; ++ region_id)
                                append(cache.bottom_surfaces, offset(layer.m_regions[region_id]->slices.filter_by_types(surfaces_bottom), top_bottom_expansion(region_id)));
//                              append(cache.bottom_surfaces, offset(layerm.fill_surfaces.filter_by_types(surfaces_bottom), top_bottom_expansion));
                            cache.bottom_surfaces = union_(cache.bottom_surfaces);
                        },
                        [&]() {
                            // Simulate single set of perimeters over all merged regions.
                            float perimeter_offset      = 0.f;
                            float perimeter_min_spacing = FLT_MAX;
                            for (size_t region_id = 0; region_id < num_regions; ++ region_id) {
                                const LayerRegion &layerm = *layer.m_regions[region_id];
                                // Calculate the maximum perimeter offset as if the slice was extruded with a single extruder only.
                                // First find the maxium number of perimeters per region slice.
                                unsigned int perimeters = 0;
                                for (const Surface &s : layerm.slices.surfaces)
                                    perimeters = std::max<unsigned int>(perimeters, s.extra_perimeters);
                                perimeters += layerm.region().config().wall_loops.value;
                                // Then calculate the infill offset.
                                if (perimeters > 0) {
                                    Flow extflow = layerm.flow(frExternalPerimeter);
                                    Flow flow    = layerm.flow(frPerimeter);
                                    perimeter_offset = std::max(perimeter_offset,
                                        0.5f * float(extflow.scaled_width() + extflow.scaled_spacing()) + (float(perimeters) - 1.f) * flow.scaled_spacing());
                                    perimeter_min_spacing = std::min(perimeter_min_spacing, float(std::min(extflow.scaled_spacing(), flow.scaled_spacing())));
                                }
                                polygons_append(cache.holes, to_polygons(layerm.fill_expolygons));
                            }
                            // For a multi-material print, simulate perimeter / infill split as if only a single extruder has been used for the whole print.
                            if (perimeter_offset > 0.) {
                                // The layer.lslices are forced to merge by expanding them first.
                                polygons_append(cache.holes, offset2(layer.lslices, 0.3f * perimeter_min_spacing, - perimeter_offset - 0.3f * perimeter_min_spacing));
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                                {
                                    Slic3r::SVG svg(debug_out_path("discover_vertical_shells-extra-holes-%d.svg", debug_idx), get_extents(layer.lslices));
                                    svg.draw(layer.lslices, "blue");
                                    svg.draw(union_ex(cache.holes), "red");
                                    svg.draw_outline(union_ex(cache.holes), "black", "blue", scale_(0.05));
                                    svg.Close();
                                }
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */
                            }
                            cache.holes = union_(cache.holes);
                        });
                }
            });
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells in parallel - end : cache top / bottom";
    }

    // With one top/bottom cache for all regions, the shell and hole accumulation in the loop below depends on nothing
    // region-specific but the shell settings and the external perimeter spacing, so a region sharing them with an earlier
    // one reuses its result instead of repeating it: that accumulation is a union over several layers of top/bottom
    // surfaces, and a multi-material print has a region per filament.
    using AccumulationKey = std::array<double, 5>;
    struct ShellAccumulation
    {
        AccumulationKey key;
        Polygons        shell;
        Polygons        holes;
    };
    const auto accumulation_key = [this](const PrintRegionConfig &region_config, const LayerRegion *layerm) {
        const EffectiveShellParameters top_shell    = effective_top_shell_parameters(*this, region_config, m_slicing_params.layer_height);
        const EffectiveShellParameters bottom_shell = effective_bottom_shell_parameters(*this, region_config, m_slicing_params.layer_height);
        return AccumulationKey{ double(top_shell.layers), top_shell.thickness,
                                double(bottom_shell.layers), bottom_shell.thickness,
                                double(layerm->flow(frExternalPerimeter).scaled_spacing()) };
    };
    const auto accumulate_shell = [this, &cache_top_botom_regions, spiral_mode, any_spiral_mode](size_t idx_layer, const PrintRegionConfig &region_config,
                                                                   const LayerRegion *layerm, Polygons &shell, Polygons &holes) {
        const Layer *layer = m_layers[idx_layer];
        const EffectiveShellParameters top_shell    = effective_top_shell_parameters(*this, region_config, m_slicing_params.layer_height);
        const EffectiveShellParameters bottom_shell = effective_bottom_shell_parameters(*this, region_config, m_slicing_params.layer_height);
    			        polygons_append(holes, cache_top_botom_regions[idx_layer].holes);
                        auto combine_holes = [&holes](const Polygons &holes2) {
                            if (holes.empty() || holes2.empty())
                                holes.clear();
                            else
                                holes = intersection(holes, holes2);
                        };
                        auto combine_shells = [&shell](const Polygons &shells2) {
                            if (shell.empty())
                                shell = std::move(shells2);
                            else if (! shells2.empty()) {
                                polygons_append(shell, shells2);
                                // Running the union_ using the Clipper library piece by piece is cheaper
                                // than running the union_ all at once.
                                shell = union_(shell);
                            }
                        };
                        static constexpr const bool one_more_layer_below_top_bottom_surfaces = false;
    			        if (int n_top_layers = top_shell.layers; n_top_layers > 0) {
                            // Gather top regions projected to this layer.
                            coordf_t print_z = layer->print_z;
                            int i = int(idx_layer) + 1;
                            int itop = int(idx_layer) + n_top_layers;
                            bool at_least_one_top_projected = false;
    	                    for (; i < int(cache_top_botom_regions.size()) &&
    	                         (i < itop || m_layers[i]->print_z - print_z < top_shell.thickness - EPSILON);
    	                        ++ i) {
                                at_least_one_top_projected = true;
    	                        const DiscoverVerticalShellsCacheEntry &cache = cache_top_botom_regions[i];
                                combine_holes(cache.holes);
                                combine_shells(cache.top_surfaces);
    	                    }
                            if (!at_least_one_top_projected && i < int(cache_top_botom_regions.size())) {
                                // Lets consider this a special case - with only 1 top solid and minimal shell thickness settings, the
                                // boundaries of solid layers are not anchored over/under perimeters, so lets fix it by adding at least one
                                // perimeter width of area
                                Polygons anchor_area = intersection(expand(cache_top_botom_regions[idx_layer].top_surfaces,
                                                                           layerm->flow(frExternalPerimeter).scaled_spacing()),
                                                                    to_polygons(m_layers[i]->lslices));
                                combine_shells(anchor_area);
                            }

                            if (one_more_layer_below_top_bottom_surfaces)
                                if (i < int(cache_top_botom_regions.size()) &&
                                    (i <= itop || m_layers[i]->bottom_z() - print_z < top_shell.thickness - EPSILON))
                                    combine_holes(cache_top_botom_regions[i].holes);
    	                }
    	                if (int n_bottom_layers = bottom_shell.layers; n_bottom_layers > 0) {
                            // Gather bottom regions projected to this layer.
                            coordf_t bottom_z = layer->bottom_z();
                            int i = int(idx_layer) - 1;
                            int ibottom = int(idx_layer) - n_bottom_layers;
                            bool at_least_one_bottom_projected = false;
                            // Above a spiral-vase band the transition layer can sit exactly at ibottom,
                            // which the default i > ibottom loop skips; extend the range only there.
                            bool extend_bottom_range_to_ibottom = false;
                            if (!spiral_mode && any_spiral_mode) {
                                int  layers_since_spiral = 0;
                                bool found_spiral_below  = false;
                                for (int li = int(idx_layer) - 1; li >= 0 && layers_since_spiral <= n_bottom_layers; ++layers_since_spiral, --li) {
                                    if (m_layers[li]->any_spiral_vase_active()) {
                                        found_spiral_below = true;
                                        break;
                                    }
                                }
                                if (found_spiral_below && layers_since_spiral > 0 && layers_since_spiral <= n_bottom_layers)
                                    extend_bottom_range_to_ibottom = true;
                            }
    	                    for (; i >= 0 &&
                                 ((extend_bottom_range_to_ibottom ? i >= ibottom : i > ibottom) || bottom_z - m_layers[i]->bottom_z() < bottom_shell.thickness - EPSILON);
    	                        -- i) {
                                if (!spiral_mode && any_spiral_mode && m_layers[i]->any_spiral_vase_active())
                                    continue;
                                at_least_one_bottom_projected = true;
    	                        const DiscoverVerticalShellsCacheEntry &cache = cache_top_botom_regions[i];
    							combine_holes(cache.holes);
                                combine_shells(cache.bottom_surfaces);
    	                    }

                            if (!at_least_one_bottom_projected && i >= 0) {
                                Polygons anchor_area = intersection(expand(cache_top_botom_regions[idx_layer].bottom_surfaces,
                                                                           layerm->flow(frExternalPerimeter).scaled_spacing()),
                                                                    to_polygons(m_layers[i]->lslices));
                                combine_shells(anchor_area);
                            }

                            if (one_more_layer_below_top_bottom_surfaces)
                                if (i >= 0 &&
                                    ((extend_bottom_range_to_ibottom ? i >= ibottom : i > ibottom) || bottom_z - m_layers[i]->print_z < bottom_shell.thickness - EPSILON))
                                    combine_holes(cache_top_botom_regions[i].holes);
    	                }
    };
    std::vector<std::vector<ShellAccumulation>> shell_accumulations(top_bottom_surfaces_all_regions ? num_layers : 0);
    if (! shell_accumulations.empty()) {
        // Every (layer, key) pair is accumulated once, before the regions, so that nothing in the loop below is shared
        // between them and they can run next to each other.
        std::vector<std::array<size_t, 3>> todo; // layer, its slot, a region holding the key
        for (size_t idx_layer = 0; idx_layer < num_layers; ++ idx_layer) {
            std::vector<ShellAccumulation> &accumulations = shell_accumulations[idx_layer];
            for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id) {
                if (this->printing_region(region_id).config().ensure_vertical_shell_thickness.value != evstAll)
                    continue;
                const LayerRegion    *layerm = m_layers[idx_layer]->m_regions[region_id];
                const AccumulationKey key    = accumulation_key(layerm->region().config(), layerm);
                if (std::none_of(accumulations.begin(), accumulations.end(), [&key](const ShellAccumulation &a) { return a.key == key; })) {
                    todo.push_back({ idx_layer, accumulations.size(), region_id });
                    accumulations.push_back({ key, {}, {} });
                }
            }
        }
        tbb::parallel_for(size_t(0), todo.size(), [this, &todo, &shell_accumulations, &accumulate_shell](size_t i) {
            m_print->throw_if_canceled();
            const LayerRegion *layerm = m_layers[todo[i][0]]->m_regions[todo[i][2]];
            ShellAccumulation &out    = shell_accumulations[todo[i][0]][todo[i][1]];
            accumulate_shell(todo[i][0], layerm->region().config(), layerm, out.shell, out.holes);
        });
        m_print->throw_if_canceled();
    }

    const auto process_region = [&](size_t region_id) {
        const PrintRegion &region = this->printing_region(region_id);
        if (region.config().ensure_vertical_shell_thickness.value != evstAll )
            // This region will be handled by discover_horizontal_shells().
            return;

        //FIXME Improve the heuristics for a grain size.
        size_t grain_size = std::max(num_layers / 16, size_t(1));

        if (! top_bottom_surfaces_all_regions) {
            // This is either a single material print, or a multi-material print and interface_shells are enabled, meaning that the vertical shell thickness
            // is calculated over a single material.
            BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells for region " << region_id << " in parallel - start : cache top / bottom";
            tbb::parallel_for(
                tbb::blocked_range<size_t>(0, num_layers, grain_size),
                [this, region_id, &cache_top_botom_regions](const tbb::blocked_range<size_t>& range) {
                    const std::initializer_list<SurfaceType> surfaces_bottom { stBottom, stBottomBridge };
                    for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++ idx_layer) {
                        m_print->throw_if_canceled();
                        Layer       &layer                = *m_layers[idx_layer];
                        LayerRegion &layerm               = *layer.m_regions[region_id];
                        float        top_bottom_expansion = float(layerm.flow(frSolidInfill).scaled_spacing()) * top_bottom_expansion_coeff;
                        // Top surfaces.
                        auto &cache = cache_top_botom_regions[idx_layer];
                        cache.top_surfaces = offset(layerm.slices.filter_by_type(stTop), top_bottom_expansion);
//                        append(cache.top_surfaces, offset(layerm.fill_surfaces.filter_by_type(stTop), top_bottom_expansion));
                        // Bottom surfaces.
                        cache.bottom_surfaces = offset(layerm.slices.filter_by_types(surfaces_bottom), top_bottom_expansion);
//                        append(cache.bottom_surfaces, offset(layerm.fill_surfaces.filter_by_types(surfaces_bottom), top_bottom_expansion));
                        // Holes over all regions. Only collect them once, they are valid for all region_id iterations.
                        if (cache.holes.empty()) {
                            for (size_t region_id = 0; region_id < layer.regions().size(); ++ region_id)
                                polygons_append(cache.holes, to_polygons(layer.regions()[region_id]->fill_expolygons));
                        }
                    }
                });
            m_print->throw_if_canceled();
            BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells for region " << region_id << " in parallel - end : cache top / bottom";
        }

        BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells for region " << region_id << " in parallel - start : ensure vertical wall thickness";
        grain_size = 1;
        tbb::parallel_for(
            tbb::blocked_range<size_t>(0, num_layers, grain_size),
            [this, region_id, &shell_accumulations, &accumulation_key, &accumulate_shell]
            (const tbb::blocked_range<size_t>& range) {
                // printf("discover_vertical_shells from %d to %d\n", range.begin(), range.end());
                for (size_t idx_layer = range.begin(); idx_layer < range.end(); ++ idx_layer) {
                    m_print->throw_if_canceled();
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
        			static size_t debug_idx = 0;
        			++ debug_idx;
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

                    Layer       	        *layer          = m_layers[idx_layer];
                    LayerRegion 	        *layerm         = layer->m_regions[region_id];
                    const PrintRegionConfig &region_config  = layerm->region().config();

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    layerm->export_region_slices_to_svg_debug("3_discover_vertical_shells-initial");
                    layerm->export_region_fill_surfaces_to_svg_debug("3_discover_vertical_shells-initial");
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

                    Flow         solid_infill_flow   = layerm->flow(frSolidInfill);
                    coord_t      infill_line_spacing = solid_infill_flow.scaled_spacing();
                    // Find a union of perimeters below / above this surface to guarantee a minimum shell thickness.
                    Polygons shell;
                    Polygons holes;
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    ExPolygons shell_ex;
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */
                    float min_perimeter_infill_spacing = float(infill_line_spacing) * 1.05f;
#if 0
// #ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    {
        				Slic3r::SVG svg_cummulative(debug_out_path("discover_vertical_shells-perimeters-before-union-run%d.svg", debug_idx), this->bounding_box());
                        for (int n = (int)idx_layer - n_extra_bottom_layers; n <= (int)idx_layer + n_extra_top_layers; ++ n) {
                            if (n < 0 || n >= (int)m_layers.size())
                                continue;
                            ExPolygons &expolys = m_layers[n]->perimeter_expolygons;
                            for (size_t i = 0; i < expolys.size(); ++ i) {
        						Slic3r::SVG svg(debug_out_path("discover_vertical_shells-perimeters-before-union-run%d-layer%d-expoly%d.svg", debug_idx, n, i), get_extents(expolys[i]));
                                svg.draw(expolys[i]);
                                svg.draw_outline(expolys[i].contour, "black", scale_(0.05));
                                svg.draw_outline(expolys[i].holes, "blue", scale_(0.05));
                                svg.Close();

                                svg_cummulative.draw(expolys[i]);
                                svg_cummulative.draw_outline(expolys[i].contour, "black", scale_(0.05));
                                svg_cummulative.draw_outline(expolys[i].holes, "blue", scale_(0.05));
                            }
                        }
                    }
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */
                    const AccumulationKey key = accumulation_key(region_config, layerm);
                    const ShellAccumulation *reused = shell_accumulations.empty() ? nullptr :
                        [&]() -> const ShellAccumulation * {
                            for (const ShellAccumulation &a : shell_accumulations[idx_layer])
                                if (a.key == key)
                                    return &a;
                            return nullptr;
                        }();
                    if (reused != nullptr) {
                        shell = reused->shell;
                        holes = reused->holes;
                    } else
                        accumulate_shell(idx_layer, region_config, layerm, shell, holes);
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    {
        				Slic3r::SVG svg(debug_out_path("discover_vertical_shells-perimeters-before-union-%d.svg", debug_idx), get_extents(shell));
                        svg.draw(shell);
                        svg.draw_outline(shell, "black", scale_(0.05));
                        svg.Close();
                    }
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */
#if 0
//                    shell = union_(shell, true);
                    shell = union_(shell, false);
#endif
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    shell_ex = union_safety_offset_ex(shell);
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

                    //if (shell.empty())
                    //    continue;

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    {
                        Slic3r::SVG svg(debug_out_path("discover_vertical_shells-perimeters-after-union-%d.svg", debug_idx), get_extents(shell));
                        svg.draw(shell_ex);
                        svg.draw_outline(shell_ex, "black", "blue", scale_(0.05));
                        svg.Close();
                    }
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    {
                        Slic3r::SVG svg(debug_out_path("discover_vertical_shells-internal-wshell-%d.svg", debug_idx), get_extents(shell));
                        svg.draw(layerm->fill_surfaces.filter_by_type(stInternal), "yellow", 0.5);
                        svg.draw_outline(layerm->fill_surfaces.filter_by_type(stInternal), "black", "blue", scale_(0.05));
                        svg.draw(shell_ex, "blue", 0.5);
                        svg.draw_outline(shell_ex, "black", "blue", scale_(0.05));
                        svg.Close();
                    }
                    {
                        Slic3r::SVG svg(debug_out_path("discover_vertical_shells-internalvoid-wshell-%d.svg", debug_idx), get_extents(shell));
                        svg.draw(layerm->fill_surfaces.filter_by_type(stInternalVoid), "yellow", 0.5);
                        svg.draw_outline(layerm->fill_surfaces.filter_by_type(stInternalVoid), "black", "blue", scale_(0.05));
                        svg.draw(shell_ex, "blue", 0.5);
                        svg.draw_outline(shell_ex, "black", "blue", scale_(0.05));
                        svg.Close();
                    }
                    {
                        Slic3r::SVG svg(debug_out_path("discover_vertical_shells-internalvoid-wshell-%d.svg", debug_idx), get_extents(shell));
                        svg.draw(layerm->fill_surfaces.filter_by_type(stInternalVoid), "yellow", 0.5);
                        svg.draw_outline(layerm->fill_surfaces.filter_by_type(stInternalVoid), "black", "blue", scale_(0.05));
                        svg.draw(shell_ex, "blue", 0.5);
                        svg.draw_outline(shell_ex, "black", "blue", scale_(0.05));
                        svg.Close();
                    }
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

                    // Trim the shells region by the internal & internal void surfaces.
                    const Polygons polygonsInternal = to_polygons(layerm->fill_surfaces.filter_by_types({ stInternal, stInternalVoid, stInternalSolid }));
                    shell = intersection(shell, polygonsInternal, ApplySafetyOffset::Yes);
                    polygons_append(shell, diff(polygonsInternal, holes));
                    if (shell.empty())
                        continue;

                    // Append the internal solids, so they will be merged with the new ones.
                    polygons_append(shell, to_polygons(layerm->fill_surfaces.filter_by_type(stInternalSolid)));

                    // These regions will be filled by a rectilinear full infill. Currently this type of infill
                    // only fills regions, which fit at least a single line. To avoid gaps in the sparse infill,
                    // make sure that this region does not contain parts narrower than the infill spacing width.
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    Polygons shell_before = shell;
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */
                    ExPolygons regularized_shell;
                    {
                        // Open to remove (filter out) regions narrower than a bit less than an infill extrusion line width.
                        // Such narrow regions are difficult to fill in with a gap fill algorithm (or Arachne), however they are most likely
                        // not needed for print stability / quality.
                        const float narrow_ensure_vertical_wall_thickness_region_radius = 0.5f * 0.65f * min_perimeter_infill_spacing;
                        // Then close gaps narrower than 1.2 * line width, such gaps are difficult to fill in with sparse infill,
                        // thus they will be merged into the solid infill.
                        const float narrow_sparse_infill_region_radius                  = 0.5f * 1.2f * min_perimeter_infill_spacing;
                        // Finally expand the infill a bit to remove tiny gaps between solid infill and the other regions.
                        const float tiny_overlap_radius                                 = 0.2f        * min_perimeter_infill_spacing;
                        regularized_shell = shrink_ex(offset2_ex(union_ex(shell),
                            // Open to remove (filter out) regions narrower than an infill extrusion line width.
                            -narrow_ensure_vertical_wall_thickness_region_radius,
                            // Then close gaps narrower than 1.2 * line width, such gaps are difficult to fill in with sparse infill.
                            narrow_ensure_vertical_wall_thickness_region_radius + narrow_sparse_infill_region_radius, jtSquare),
                            // Finally expand the infill a bit to remove tiny gaps between solid infill and the other regions.
                            narrow_sparse_infill_region_radius - tiny_overlap_radius, jtSquare);

                        Polygons object_volume;
                        Polygons internal_volume;
                        {
                            if (idx_layer > 0 && idx_layer + 1 < m_layers.size())
                                object_volume = to_polygons(intersection_ex_by_piece(m_layers[idx_layer - 1]->lslices, to_polygons(m_layers[idx_layer + 1]->lslices)));
                            internal_volume = closing(polygonsInternal, SCALED_EPSILON);
                        }

                        // The regularization operation may cause scattered tiny drops on the smooth parts of the model, filter them out
                        // If the region checks both following conditions, it is removed:
                        //   1. the area is very small,
                        //      OR the area is quite small and it is fully wrapped in model (not visible)
                        //      the in-model condition is there due to small sloping surfaces, e.g. top of the hull of the benchy
                        //   2. the area does not fully cover an internal polygon
                        //         This is there mainly for a very thin parts, where the solid layers would be missing if the part area is quite small
                        // Both tests below compare a small piece against the whole layer. Done literally, that is
                        // quadratic in the number of pieces, which is what a layer split up by colour painting has,
                        // so each is restricted to the part of the layer near the piece with an identical result:
                        // object_volume is clipped to the piece's box, and only the internal polygons whose box meets
                        // the expanded piece take part in the count, since the others pass through the difference
                        // unchanged and add the same number to both sides of it.
                        std::vector<BoundingBox> internal_bboxes;
                        internal_bboxes.reserve(internal_volume.size());
                        for (const Polygon &poly : internal_volume)
                            internal_bboxes.emplace_back(get_extents(poly));
                        regularized_shell.erase(std::remove_if(regularized_shell.begin(), regularized_shell.end(),
                                                               [&internal_volume, &internal_bboxes, &min_perimeter_infill_spacing,
                                                                &object_volume](const ExPolygon &p) {
                                                                   const bool small = p.area() < min_perimeter_infill_spacing * scaled(1.5) ||
                                                                                      (p.area() < min_perimeter_infill_spacing * scaled(8.0) &&
                                                                                       diff(to_polygons(p),
                                                                                            ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                                                                                                object_volume, get_extents(p).inflated(SCALED_EPSILON)))
                                                                                           .empty());
                                                                   if (!small)
                                                                       return false;
                                                                   const Polygons    expanded = expand(to_polygons(p), min_perimeter_infill_spacing);
                                                                   const BoundingBox bbox     = get_extents(expanded);
                                                                   Polygons          nearby;
                                                                   for (size_t i = 0; i < internal_volume.size(); ++i)
                                                                       if (internal_bboxes[i].overlap(bbox))
                                                                           nearby.emplace_back(internal_volume[i]);
                                                                   return diff(nearby, expanded).size() >= nearby.size();
                                                               }),
                                                regularized_shell.end());
                    }
                    if (regularized_shell.empty())
                        continue;

                    ExPolygons new_internal_solid = intersection_ex(polygonsInternal, regularized_shell);
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    {
                        Slic3r::SVG svg(debug_out_path("discover_vertical_shells-regularized-%d.svg", debug_idx), get_extents(shell_before));
                        // Source shell.
                        svg.draw(union_safety_offset_ex(shell_before));
                        // Shell trimmed to the internal surfaces.
                        svg.draw_outline(union_safety_offset_ex(shell), "black", "blue", scale_(0.05));
                        // Regularized infill region.
                        svg.draw_outline(new_internal_solid, "red", "magenta", scale_(0.05));
                        svg.Close();
                    }
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

                    // Trim the internal & internalvoid by the shell.
                    const Polygons     regularized_shell_polygons = to_polygons(regularized_shell);
                    Slic3r::ExPolygons new_internal = diff_ex_by_piece(to_expolygons(layerm->fill_surfaces.filter_by_type(stInternal)), regularized_shell_polygons);
                    Slic3r::ExPolygons new_internal_void = diff_ex_by_piece(to_expolygons(layerm->fill_surfaces.filter_by_type(stInternalVoid)), regularized_shell_polygons);

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
                    {
                        SVG::export_expolygons(debug_out_path("discover_vertical_shells-new_internal-%d.svg", debug_idx), get_extents(shell), new_internal, "black", "blue", scale_(0.05));
        				SVG::export_expolygons(debug_out_path("discover_vertical_shells-new_internal_void-%d.svg", debug_idx), get_extents(shell), new_internal_void, "black", "blue", scale_(0.05));
        				SVG::export_expolygons(debug_out_path("discover_vertical_shells-new_internal_solid-%d.svg", debug_idx), get_extents(shell), new_internal_solid, "black", "blue", scale_(0.05));
                    }
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */

                    // Assign resulting internal surfaces to layer.
                    layerm->fill_surfaces.keep_types({ stTop, stBottom, stBottomBridge });
                    layerm->fill_surfaces.append(new_internal,       stInternal);
                    layerm->fill_surfaces.append(new_internal_void,  stInternalVoid);
                    layerm->fill_surfaces.append(new_internal_solid, stInternalSolid);
                } // for each layer
            });
        m_print->throw_if_canceled();
        BOOST_LOG_TRIVIAL(debug) << "Discovering vertical shells for region " << region_id << " in parallel - end";

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
		for (size_t idx_layer = 0; idx_layer < m_layers.size(); ++idx_layer) {
			LayerRegion *layerm = m_layers[idx_layer]->get_region(region_id);
			layerm->export_region_slices_to_svg_debug("3_discover_vertical_shells-final");
			layerm->export_region_fill_surfaces_to_svg_debug("3_discover_vertical_shells-final");
		}
#endif /* SLIC3R_DEBUG_SLICE_PROCESSING */
    }; // for each region
    if (top_bottom_surfaces_all_regions)
        // Nothing is shared between the regions, and a layer cut through a fine relief takes far longer than the others,
        // so they run next to each other instead of one after another.
        tbb::parallel_for(size_t(0), this->num_printing_regions(), process_region);
    else
        // Here every region fills the one top/bottom cache with its own surfaces first.
        for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id)
            process_region(region_id);
} // void PrintObject::discover_vertical_shells()

// #define DEBUG_BRIDGE_OVER_INFILL
#ifdef DEBUG_BRIDGE_OVER_INFILL
template<typename T> void debug_draw(std::string name, const T& a, const T& b, const T& c, const T& d)
{
        std::vector<std::string> colors = {"red", "green", "blue", "orange"};
    BoundingBox              bbox   = get_extents(a);
    bbox.merge(get_extents(b));
    bbox.merge(get_extents(c));
    bbox.merge(get_extents(d));
    bbox.offset(scale_(1.));
    ::Slic3r::SVG svg(debug_out_path(name.c_str()).c_str(), bbox);   
    svg.draw(a, colors[0], scale_(0.3));
    svg.draw(b, colors[1], scale_(0.23));
    svg.draw(c, colors[2], scale_(0.16));
    svg.draw(d, colors[3], scale_(0.10));
    svg.Close();
}
#endif

// Whether a fill surface of the layer with the given id prints at full density, by the density Fill.cpp gives its type, once
// bridge_over_infill() and combine_infill() have run.
static bool prints_dense(const Surface &surface, const PrintRegionConfig &region_config, const PrintObjectConfig &object_config, size_t layer_id)
{
    switch (surface.surface_type) {
    case stInternal: return region_config.sparse_infill_density.value == 100;
    case stTop: return region_config.top_surface_density.value == 100;
    case stBottom: return region_config.bottom_surface_density.value == 100;
    case stBottomBridge: return region_config.bridge_density.value == 100;
    case stInternalSolid:
        // Elephant foot compensation thins it on the layers just above the first, and combining infill leaves voids below
        // the top layer of each group.
        if (region_config.infill_combination.value ||
            (object_config.elefant_foot_layers_density.value < 100 && layer_id > 0 &&
             layer_id <= size_t(object_config.elefant_foot_compensation_layers.value)))
            return false;
        // Where it lies over sparse infill, bridge_over_infill() turns it into an internal bridge.
        [[fallthrough]];
    case stInternalBridge:
    case stSecondInternalBridge:
    case stInternalAfterExternalBridge:
        return region_config.bridge_density.value == 100 && object_config.internal_bridge_density.value == 100;
    default: return false;
    }
}

// This method applies bridge flow to the first internal solid layer above sparse infill.
void PrintObject::bridge_over_infill()
{
    BOOST_LOG_TRIVIAL(info) << "Bridge over infill - Start" << log_memory_info();
    struct CandidateSurface
    {
        CandidateSurface(const Surface     *original_surface,
                         int                layer_index,
                         Polygons           new_polys,
                         const LayerRegion *region,
                         double             bridge_angle)
            : original_surface(original_surface)
            , layer_index(layer_index)
            , new_polys(new_polys)
            , region(region)
            , bridge_angle(bridge_angle)
        {}
        const Surface     *original_surface;
        int                layer_index;
        Polygons           new_polys;
        const LayerRegion *region;
        double             bridge_angle;
    };

    std::map<size_t, std::vector<CandidateSurface>> surfaces_by_layer;
    // Orca:
    // Detect use of lightning infill. Moved earlier in the function to pass to the gather and filter surfaces threads.
    bool has_lightning_infill = false;
    for (size_t i = 0; i < this->num_printing_regions(); i++) {
        if (this->printing_region(i).config().sparse_infill_pattern == ipLightning) {
            has_lightning_infill = true;
            break;
        }
    }

    // SECTION to gather and filter surfaces for expanding, and then cluster them by layer
    {
        tbb::concurrent_vector<CandidateSurface> candidate_surfaces;
        tbb::parallel_for(tbb::blocked_range<size_t>(0, this->layers().size()), [po = static_cast<const PrintObject *>(this), &candidate_surfaces](tbb::blocked_range<size_t> r) {
            PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
            for (size_t lidx = r.begin(); lidx < r.end(); lidx++) {
                const Layer *layer = po->get_layer(lidx);
                if (layer->lower_layer == nullptr) {
                    continue;
                }
                double spacing = layer->regions().front()->flow(frSolidInfill).scaled_spacing();
                // unsupported area will serve as a filter for polygons worth bridging.
                Polygons   unsupported_area;
                Polygons   lower_layer_solids;
                // Whether every fill surface of the lower layer prints at full density, which the early-out below needs. Kept
                // apart from the unchanged rule for what counts as a solid to expand.
                bool       dense_below = true;
                for (const LayerRegion *region : layer->lower_layer->regions()) {
                    Polygons fill_polys = to_polygons(region->fill_expolygons);
                    // initially consider the whole layer unsupported, but also gather solid layers to later cut off supported parts
                    unsupported_area.insert(unsupported_area.end(), fill_polys.begin(), fill_polys.end());
                    for (const Surface &surface : region->fill_surfaces) {
                        if (surface.surface_type != stInternal || region->region().config().sparse_infill_density.value == 100) {
                            Polygons p = to_polygons(surface.expolygon);
                            lower_layer_solids.insert(lower_layer_solids.end(), p.begin(), p.end());
                        }
                        dense_below = dense_below && prints_dense(surface, region->region().config(), po->config(), layer->lower_layer->id());
                    }
                }
                unsupported_area = closing(unsupported_area, float(SCALED_EPSILON));
                
                // Orca:
                // Don't filter small internal unsupported areas if the user has requested so.
                double expansion_multiplier = 3;
                if(po->config().dont_filter_internal_bridges.value !=ibfDisabled){
                    expansion_multiplier = 1;
                }
                // By expanding the lower layer solids, we avoid making bridges from the tiny internal overhangs that are (very likely) supported by previous layer solids
                // NOTE that we cannot filter out polygons worth bridging by their area, because sometimes there is a very small internal island that will grow into large hole
                lower_layer_solids = shrink(lower_layer_solids, 1 * spacing); // first remove thin regions that will not support anything
                // By shrinking the unsupported area, we avoid making bridges from narrow ensuring region along perimeters.
                unsupported_area   = shrink(unsupported_area, expansion_multiplier * spacing);
                // Then expand the solids back (opening), and further for parts supported by internal solids. Over a lower layer
                // printed at full density the expansion nearly always covers everything, which diff_expanded() proves at a
                // fraction of the cost. Where Clipper's own offset decimation folds a sliver of solid thinner than about 0.01
                // of the reach, about 16 µm here, its result may differ from the full expansion's; that is accepted.
                const float reach  = float((1 + expansion_multiplier) * spacing);
                unsupported_area   = dense_below ? diff_expanded(unsupported_area, lower_layer_solids, reach) :
                                                   diff(unsupported_area, expand(lower_layer_solids, reach));
                
                for (const LayerRegion *region : layer->regions()) {
                    SurfacesPtr region_internal_solids = region->fill_surfaces.filter_by_type(stInternalSolid);
                    for (const Surface *s : region_internal_solids) {
                        Polygons unsupported         = intersection(to_polygons(s->expolygon), unsupported_area);
                        
                        // Orca: If the user has selected to always support internal overhanging regions, no matter how small
                        // skip the filtering
                        if (po->config().dont_filter_internal_bridges.value == ibfNofilter){
                            // expand the unsupported area by 4x spacing to trigger internal bridging
                            unsupported = expand(unsupported, 4 * spacing);
                            candidate_surfaces.push_back(CandidateSurface(s, lidx, unsupported, region, 0));
                        }else{
                            // The following flag marks those surfaces, which overlap with unuspported area, but at least part of them is supported.
                            // These regions can be filtered by area, because they for sure are touching solids on lower layers, and it does not make sense to bridge their tiny overhangs
                            bool     partially_supported = area(unsupported) < area(to_polygons(s->expolygon)) - EPSILON;
                            if (!unsupported.empty() && (!partially_supported || area(unsupported) > 3 * 3 * spacing * spacing)) {
                                Polygons worth_bridging = intersection(to_polygons(s->expolygon), expand(unsupported, 4 * spacing));
                                // after we extracted the part worth briding, we go over the leftovers and merge the tiny ones back, to not brake the surface too much
                                for (const Polygon& p : diff(to_polygons(s->expolygon), expand(worth_bridging, spacing))) {
                                    double area = p.area();
                                    if (area < spacing * scale_(12.0) && area > spacing * spacing) {
                                        worth_bridging.push_back(p);
                                    }
                                }
                                worth_bridging = intersection(closing(worth_bridging, float(SCALED_EPSILON)), s->expolygon);
                                candidate_surfaces.push_back(CandidateSurface(s, lidx, worth_bridging, region, 0));
                                
#ifdef DEBUG_BRIDGE_OVER_INFILL
                                debug_draw(std::to_string(lidx) + "_candidate_surface_" + std::to_string(area(s->expolygon)),
                                           to_lines(region->layer()->lslices), to_lines(s->expolygon), to_lines(worth_bridging),
                                           to_lines(unsupported_area));
#endif
#ifdef DEBUG_BRIDGE_OVER_INFILL
                                debug_draw(std::to_string(lidx) + "_candidate_processing_" + std::to_string(area(unsupported)),
                                           to_lines(unsupported), to_lines(intersection(to_polygons(s->expolygon), expand(unsupported, 5 * spacing))),
                                           to_lines(diff(to_polygons(s->expolygon), expand(worth_bridging, spacing))),
                                           to_lines(unsupported_area));
#endif
                            }
                        }
                    }
                }
            }
        });

        for (const CandidateSurface &c : candidate_surfaces) {
            surfaces_by_layer[c.layer_index].push_back(c);
        }
    }

    // LIGHTNING INFILL SECTION - If lightning infill is used somewhere, we check the areas that are going to be bridges, and those that rely on the
    // lightning infill under them get expanded. This somewhat helps to ensure that most of the extrusions are anchored to the lightning infill at the ends.
    // It requires modifying this instance of print object in a specific way, so that we do not invalidate the pointers in our surfaces_by_layer structure.
    if (has_lightning_infill) {
        // Prepare backup data for the Layer Region infills. Before modfiyng the layer region, we backup its fill surfaces by moving! them into this map.
        // then a copy is created, modifiyed and passed to lightning infill generator. After generator is created, we restore the original state of the fills
        // again by moving the data from this map back to the layer regions. This ensures that pointers to surfaces stay valid.
        std::map<size_t, std::map<const LayerRegion *, SurfaceCollection>> backup_surfaces;
        for (size_t lidx = 0; lidx < this->layer_count(); lidx++) {
            backup_surfaces[lidx] = {};
        }

        // ORCA: Two-phase split (collect-then-apply) to eliminate a data race in
        // the original single-phase parallel_for, where iteration `lidx` read
        // m_layers[lidx-1]->regions()->fill_surfaces (its lower_layer) to compute
        // `lightning_fill`, while iteration `lidx-1`, on an adjacent TBB block,
        // was concurrently std::move-ing / emplace_back-ing into that same
        // SurfaceCollection.
        //
        // Semantic choice — read ORIGINAL surfaces in Phase 1:
        // The lower_layer that iteration `lidx` looks at is the *current* layer
        // for iteration `lidx-1`, which Phase 2 will modify. We therefore have to
        // pick whether Phase 1 sees that layer's pre-modification or
        // post-modification state. We deliberately use the original (pre-modification)
        // state, for two reasons:
        //   1. The gate is asking "does the layer below use lightning sparse
        //      infill?" — that's a property of the layer's configuration plus its
        //      original sparse-infill classification. Phase 2's edits only carve
        //      a small overhang-aligned slice of sparse into solid; they do not
        //      change whether the layer is using lightning. The realistic gate
        //      answer is the same either way.
        //   2. Each layer's solid expansion is meant to give its OWN lower_layer
        //      something to anchor lightning lines onto. Cascading the gate
        //      across layers ("skip mine because the layer below already did
        //      some") would invert that intent and force a serial Phase 2.
        // The original racy code didn't actually implement either choice
        // consistently — it returned whichever bytes happened to be in the
        // vector when the thread arrived. This split makes the behaviour
        // defined, deterministic across runs and platforms, and equivalent to
        // a clean sequential implementation that gathered all gates first and
        // then applied modifications.
        //
        // Phase 1: read-only — for each layer, determine whether its lower_layer
        // has any stInternal area inside a lightning-infill region. That's the
        // sole purpose of `lightning_fill` in the original code: a gate. Capture
        // it once into a per-layer bool, derived from the original (unmodified)
        // surfaces, so the gate is platform-independent and order-independent.
        std::vector<char> needs_lightning_expansion(this->layers().size(), 0);
        tbb::parallel_for(tbb::blocked_range<size_t>(0, this->layers().size()), [po = this, &surfaces_by_layer,
                                                                                 &needs_lightning_expansion](tbb::blocked_range<size_t> r) {
            PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
            for (size_t lidx = r.begin(); lidx < r.end(); lidx++) {
                if (surfaces_by_layer.find(lidx) == surfaces_by_layer.end())
                    continue;
                const Layer *layer = po->get_layer(lidx);
                const Layer *lower_layer = layer->lower_layer;
                if (lower_layer == nullptr)
                    continue;
                for (const LayerRegion *region : lower_layer->regions()) {
                    if (region->region().config().sparse_infill_pattern == ipLightning
                        && ! region->fill_surfaces.filter_by_type(stInternal).empty()) {
                        needs_lightning_expansion[lidx] = 1;
                        break;
                    }
                }
            }
        });

        // Phase 2: write-only — each iteration mutates only m_layers[lidx]'s
        // fill_surfaces and never reads any other layer's surfaces. Different
        // iterations write to disjoint LayerRegion::fill_surfaces vectors, so
        // there is no aliasing between worker threads.
        tbb::parallel_for(tbb::blocked_range<size_t>(0, this->layers().size()), [po = this, &backup_surfaces,
                                                                                 &surfaces_by_layer,
                                                                                 &needs_lightning_expansion](tbb::blocked_range<size_t> r) {
            PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
            for (size_t lidx = r.begin(); lidx < r.end(); lidx++) {
                if (! needs_lightning_expansion[lidx])
                    continue;

                Layer *layer = po->get_layer(lidx);

                for (LayerRegion *region : layer->regions()) {
                    backup_surfaces[lidx][region] = std::move(
                        region->fill_surfaces); // Make backup copy by move!! so that pointers in candidate surfaces stay valid
                    // Copy the surfaces back, this will make copy, but we will later discard it anyway
                    region->fill_surfaces = backup_surfaces[lidx][region];
                }

                for (LayerRegion *region : layer->regions()) {
                    ExPolygons sparse_infill = to_expolygons(region->fill_surfaces.filter_by_type(stInternal));
                    ExPolygons solid_infill  = to_expolygons(region->fill_surfaces.filter_by_type(stInternalSolid));

                    if (sparse_infill.empty()) {
                        break;
                    }
                    for (const auto &surface : surfaces_by_layer[lidx]) {
                        if (surface.region != region)
                            continue;
                        ExPolygons expansion = intersection_ex(sparse_infill, expand(surface.new_polys, scaled<float>(3.0)));
                        solid_infill.insert(solid_infill.end(), expansion.begin(), expansion.end());
                    }

                    solid_infill  = union_safety_offset_ex(solid_infill);
                    sparse_infill = diff_ex(sparse_infill, solid_infill);

                    region->fill_surfaces.remove_types({stInternalSolid, stInternal});
                    for (const ExPolygon &ep : solid_infill) {
                        region->fill_surfaces.surfaces.emplace_back(stInternalSolid, ep);
                    }
                    for (const ExPolygon &ep : sparse_infill) {
                        region->fill_surfaces.surfaces.emplace_back(stInternal, ep);
                    }
                }
            }
        });

        // Use the modified surfaces to generate expanded lightning anchors
        this->m_lightning_generator = this->prepare_lightning_infill_data();

        // And now restore carefully the original surfaces, again using move to avoid reallocation and preserving the validity of the
        // pointers in surface candidates
        for (size_t lidx = 0; lidx < this->layer_count(); lidx++) {
            Layer *layer = this->get_layer(lidx);
            for (LayerRegion *region : layer->regions()) {
                if (backup_surfaces[lidx].find(region) != backup_surfaces[lidx].end()) {
                    region->fill_surfaces = std::move(backup_surfaces[lidx][region]);
                }
            }
        }
    }

    std::map<size_t, Polylines> infill_lines;
    // SECTION to generate infill polylines
    {
        std::vector<std::pair<const Surface *, const Layer *>> surfaces_w_layer;
        for (const auto &pair : surfaces_by_layer) {
            for (const CandidateSurface &c : pair.second) {
                surfaces_w_layer.emplace_back(c.original_surface, c.region->m_layer);
            }
        }

        this->m_adaptive_fill_octrees = this->prepare_adaptive_infill_data(surfaces_w_layer);
        this->m_adaptive_infill_fields    = this->prepare_adaptive_infill_fields();

        std::vector<size_t> layers_to_generate_infill;
        for (const auto &pair : surfaces_by_layer) {
            assert(pair.first > 0);
            infill_lines[pair.first - 1] = {};
            layers_to_generate_infill.push_back(pair.first - 1);
        }

        tbb::parallel_for(tbb::blocked_range<size_t>(0, layers_to_generate_infill.size()), [po = static_cast<const PrintObject *>(this),
                                                                                            &layers_to_generate_infill,
                                                                                            &infill_lines](tbb::blocked_range<size_t> r) {
            PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
            for (size_t job_idx = r.begin(); job_idx < r.end(); job_idx++) {
                size_t lidx = layers_to_generate_infill[job_idx];
                infill_lines.at(
                    lidx) = po->get_layer(lidx)->generate_sparse_infill_polylines_for_anchoring(&po->m_adaptive_fill_octrees,
                                                                                                po->m_lightning_generator.get());
            }
        });
#ifdef DEBUG_BRIDGE_OVER_INFILL
        for (const auto &il : infill_lines) {
            debug_draw(std::to_string(il.first) + "_infill_lines", to_lines(get_layer(il.first)->lslices), to_lines(il.second), {}, {});
        }
#endif
    }

    // cluster layers by depth needed for thick bridges. Each cluster is to be processed by single thread sequentially, so that bridges cannot appear one on another
    std::vector<std::vector<size_t>> clustered_layers_for_threads;
    float target_flow_height_factor = 0.9f;
    {
        std::vector<size_t> layers_with_candidates;
        std::map<size_t, Polygons> layer_area_covered_by_candidates;
        for (const auto& pair : surfaces_by_layer) {
            layers_with_candidates.push_back(pair.first);
            layer_area_covered_by_candidates[pair.first] = {};
        }

        // prepare inflated filter for each candidate on each layer. layers will be put into single thread cluster if they are close to each other (z-axis-wise)
        // and if the inflated AABB polygons overlap somewhere
        tbb::parallel_for(tbb::blocked_range<size_t>(0, layers_with_candidates.size()), [&layers_with_candidates, &surfaces_by_layer,
                                                                                         &layer_area_covered_by_candidates](
                                                                                            tbb::blocked_range<size_t> r) {
            PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
            for (size_t job_idx = r.begin(); job_idx < r.end(); job_idx++) {
                size_t lidx = layers_with_candidates[job_idx];
                for (const auto &candidate : surfaces_by_layer.at(lidx)) {
                    Polygon candiate_inflated_aabb = get_extents(candidate.new_polys).inflated(scale_(7)).polygon();
                    layer_area_covered_by_candidates.at(lidx) = union_(layer_area_covered_by_candidates.at(lidx),
                                                                       Polygons{candiate_inflated_aabb});
                }
            }
        });

        // note: surfaces_by_layer is ordered map
        for (auto pair : surfaces_by_layer) {
            if (clustered_layers_for_threads.empty() ||
                this->get_layer(clustered_layers_for_threads.back().back())->print_z <
                    this->get_layer(pair.first)->print_z -
                        this->get_layer(pair.first)->regions()[0]->bridging_flow(frSolidInfill, true).height() * target_flow_height_factor -
                        EPSILON ||
                intersection(layer_area_covered_by_candidates[clustered_layers_for_threads.back().back()],
                             layer_area_covered_by_candidates[pair.first])
                    .empty()) {
                clustered_layers_for_threads.push_back({pair.first});
            } else {
                clustered_layers_for_threads.back().push_back(pair.first);
            }
        }

#ifdef DEBUG_BRIDGE_OVER_INFILL
        std::cout << "BRIDGE OVER INFILL CLUSTERED LAYERS FOR SINGLE THREAD" << std::endl;
        for (auto cluster : clustered_layers_for_threads) {
            std::cout << "CLUSTER: ";
            for (auto l : cluster) {
                std::cout << l << "  ";
            }
            std::cout << std::endl;
        }
#endif
    }

    // LAMBDA to gather areas with sparse infill deep enough that we can fit thick bridges there.
    auto gather_areas_w_depth = [target_flow_height_factor](const PrintObject *po, int lidx, float target_flow_height) {
        // Gather layers sparse infill areas, to depth defined by used bridge flow
        ExPolygons layers_sparse_infill{};
        ExPolygons not_sparse_infill{};
        double   bottom_z = po->get_layer(lidx)->print_z - target_flow_height * target_flow_height_factor - EPSILON;
        for (int i = int(lidx) - 1; i >= 0; --i) {
            // Stop iterating if layer is lower than bottom_z and at least one iteration was made
            const Layer *layer = po->get_layer(i);
            if (layer->print_z < bottom_z && i < int(lidx) - 1)
                break;

            for (const LayerRegion *region : layer->regions()) {
                bool has_low_density = region->region().config().sparse_infill_density.value < 100;
                for (const Surface &surface : region->fill_surfaces) {
                    if ((surface.surface_type == stInternal && has_low_density) || surface.surface_type == stInternalVoid ) {
                        layers_sparse_infill.push_back(surface.expolygon);
                    } else {
                        not_sparse_infill.push_back(surface.expolygon);
                    }
                }
            }
        }
        layers_sparse_infill = union_ex(layers_sparse_infill);
        layers_sparse_infill = closing_ex(layers_sparse_infill, float(SCALED_EPSILON));
        not_sparse_infill    = union_ex(not_sparse_infill);
        not_sparse_infill    = closing_ex(not_sparse_infill, float(SCALED_EPSILON));
        return diff(layers_sparse_infill, not_sparse_infill);
    };

    // Orca: Derive the fallback bridge direction from the supplied anchor geometry.
    // Pattern-specific angle selection belongs at the call site, where the supporting
    // layer and region are known; this helper must not override it with a base config angle.
    auto determine_bridging_angle = [](const Polygons &bridged_area, const Lines &anchors) {
        AABBTreeLines::LinesDistancer<Line> lines_tree(anchors);

        std::map<double, int> counted_directions;
        for (const Polygon &p : bridged_area) {
            double acc_distance = 0;
            for (int point_idx = 0; point_idx < int(p.points.size()) - 1; ++point_idx) {
                Vec2d  start        = p.points[point_idx].cast<double>();
                Vec2d  next         = p.points[point_idx + 1].cast<double>();
                Vec2d  v            = next - start; // vector from next to current
                double dist_to_next = v.norm();
                acc_distance += dist_to_next;
                if (acc_distance > scaled(2.0)) {
                    acc_distance = 0.0;
                    v.normalize();
                    int   lines_count = int(std::ceil(dist_to_next / scaled(2.0)));
                    float step_size   = dist_to_next / lines_count;
                    for (int i = 0; i < lines_count; ++i) {
                        Point a                   = (start + v * (i * step_size)).cast<coord_t>();
                        auto [distance, index, p] = lines_tree.distance_from_lines_extra<false>(a);
                        double angle = lines_tree.get_line(index).orientation();
                        if (angle > PI) {
                            angle -= PI;
                        }
                        angle += PI * 0.5;
                        counted_directions[angle]++;
                    }
                }
            }
        }

        std::pair<double, int> best_dir{0, 0};
        // sliding window accumulation
        for (const auto &dir : counted_directions) {
            int    score_acc          = 0;
            double dir_acc            = 0;
            double window_start_angle = dir.first - PI * 0.1;
            double window_end_angle   = dir.first + PI * 0.1;
            for (auto dirs_window = counted_directions.lower_bound(window_start_angle);
                 dirs_window != counted_directions.upper_bound(window_end_angle); dirs_window++) {
                dir_acc += dirs_window->first * dirs_window->second;
                score_acc += dirs_window->second;
            }
            // current span of directions is 0.5 PI to 1.5 PI (due to the aproach.). Edge values should also account for the
            //  opposite direction.
            if (window_start_angle < 0.5 * PI) {
                for (auto dirs_window = counted_directions.lower_bound(1.5 * PI - (0.5 * PI - window_start_angle));
                     dirs_window != counted_directions.end(); dirs_window++) {
                    dir_acc += (dirs_window->first - PI) * dirs_window->second;
                    score_acc += dirs_window->second;
                }
            }
            if (window_start_angle > 1.5 * PI) {
                for (auto dirs_window = counted_directions.begin();
                     dirs_window != counted_directions.upper_bound(window_start_angle - 1.5 * PI); dirs_window++) {
                    dir_acc += (dirs_window->first + PI) * dirs_window->second;
                    score_acc += dirs_window->second;
                }
            }

            if (score_acc > best_dir.second) {
                best_dir = {dir_acc / score_acc, score_acc};
            }
        }
        double bridging_angle = best_dir.first;
        if (bridging_angle == 0) {
            bridging_angle = 0.001;
        }

        return bridging_angle;
    };

    // Orca: Extend scan sections to the nearest anchors and reconstruct the bridge area.
    // scan_spacing controls boundary sampling independently of the extrusion spacing;
    // anchoring overlap and smoothing thresholds still use the physical bridging flow.
    auto construct_anchored_polygon = [](Polygons bridged_area, Lines anchors, const Flow &bridging_flow, double bridging_angle,
                                         coord_t scan_spacing, bool restore_anchors = false) {
        auto lines_rotate = [](Lines &lines, double cos_angle, double sin_angle) {
            for (Line &l : lines) {
                double ax = double(l.a.x());
                double ay = double(l.a.y());
                l.a.x()   = coord_t(round(cos_angle * ax - sin_angle * ay));
                l.a.y()   = coord_t(round(cos_angle * ay + sin_angle * ax));
                double bx = double(l.b.x());
                double by = double(l.b.y());
                l.b.x()   = coord_t(round(cos_angle * bx - sin_angle * by));
                l.b.y()   = coord_t(round(cos_angle * by + sin_angle * bx));
            }
        };

        auto segments_overlap = [](coord_t alow, coord_t ahigh, coord_t blow, coord_t bhigh) {
            return (alow >= blow && alow <= bhigh) || (ahigh >= blow && ahigh <= bhigh) || (blow >= alow && blow <= ahigh) ||
                   (bhigh >= alow && bhigh <= ahigh);
        };

        Polygons expanded_bridged_area{};
        double   aligning_angle = -bridging_angle + PI * 0.5;
        {
            polygons_rotate(bridged_area, aligning_angle);
            lines_rotate(anchors, cos(aligning_angle), sin(aligning_angle));
            BoundingBox bb_x = get_extents(bridged_area);
            BoundingBox bb_y = get_extents(anchors);

            const size_t n_vlines = (bb_x.max.x() - bb_x.min.x() + scan_spacing - 1) / scan_spacing;
            std::vector<Line> vertical_lines(n_vlines);
            for (size_t i = 0; i < n_vlines; i++) {
                // Orca: Sample the center of each reconstructed strip. Its edges lie
                // half a scan step away, even when the sampling is finer than extrusion.
                coord_t x           = bb_x.min.x() + (i + 0.5) * scan_spacing;
                coord_t y_min       = bb_y.min.y() - bridging_flow.scaled_spacing();
                coord_t y_max       = bb_y.max.y() + bridging_flow.scaled_spacing();
                vertical_lines[i].a = Point{x, y_min};
                vertical_lines[i].b = Point{x, y_max};
            }

            // The vertical lines only span the bridged area's x range, so anchors entirely outside it can never be
            // hit. Leaving them out gives the same intersections without building a tree over the whole layer's
            // boundary for every bridge.
            const coord_t scan_x_min = bb_x.min.x();
            const coord_t scan_x_max = bb_x.min.x() + coord_t(n_vlines) * scan_spacing;
            anchors.erase(std::remove_if(anchors.begin(), anchors.end(),
                                         [scan_x_min, scan_x_max](const Line &l) {
                                             return std::max(l.a.x(), l.b.x()) < scan_x_min || std::min(l.a.x(), l.b.x()) > scan_x_max;
                                         }),
                          anchors.end());
            auto anchors_and_walls_tree = AABBTreeLines::LinesDistancer<Line>{std::move(anchors)};
            auto bridged_area_tree      = AABBTreeLines::LinesDistancer<Line>{to_lines(bridged_area)};

            std::vector<std::vector<Line>> polygon_sections(n_vlines);
            for (size_t i = 0; i < n_vlines; i++) {
                auto area_intersections = bridged_area_tree.intersections_with_line<true>(vertical_lines[i]);
                for (int intersection_idx = 0; intersection_idx < int(area_intersections.size()) - 1; intersection_idx++) {
                    if (bridged_area_tree.outside(
                            (area_intersections[intersection_idx].first + area_intersections[intersection_idx + 1].first) / 2) < 0) {
                        polygon_sections[i].emplace_back(area_intersections[intersection_idx].first,
                                                         area_intersections[intersection_idx + 1].first);
                    }
                }
                auto anchors_intersections = anchors_and_walls_tree.intersections_with_line<true>(vertical_lines[i]);

                for (Line &section : polygon_sections[i]) {
                    // Orca: A repaired boundary may already overlap its anchor by one flow width.
                    // Include that overlap in the search so restoring rounded corners does not
                    // extend every already anchored section into the next sparse infill cell.
                    const coord_t overlap = restore_anchors ? bridging_flow.scaled_width() + SCALED_EPSILON : 0;
                    auto maybe_below_anchor = std::upper_bound(anchors_intersections.rbegin(), anchors_intersections.rend(), section.a + Point{0, overlap},
                                                               [](const Point &a, const std::pair<Point, size_t> &b) {
                                                                   return a.y() > b.first.y();
                                                               });
                    if (maybe_below_anchor != anchors_intersections.rend()) {
                        section.a = maybe_below_anchor->first;
                        section.a.y() -= bridging_flow.scaled_width() * (0.5 + 0.5);
                    }

                    auto maybe_upper_anchor = std::upper_bound(anchors_intersections.begin(), anchors_intersections.end(), section.b - Point{0, overlap},
                                                               [](const Point &a, const std::pair<Point, size_t> &b) {
                                                                   return a.y() < b.first.y();
                                                               });
                    if (maybe_upper_anchor != anchors_intersections.end()) {
                        section.b = maybe_upper_anchor->first;
                        section.b.y() += bridging_flow.scaled_width() * (0.5 + 0.5);
                    }
                }

                for (int section_idx = 0; section_idx < int(polygon_sections[i].size()) - 1; section_idx++) {
                    Line &section_a = polygon_sections[i][section_idx];
                    Line &section_b = polygon_sections[i][section_idx + 1];
                    if (segments_overlap(section_a.a.y(), section_a.b.y(), section_b.a.y(), section_b.b.y())) {
                        section_b.a = section_a.a.y() < section_b.a.y() ? section_a.a : section_b.a;
                        section_b.b = section_a.b.y() < section_b.b.y() ? section_b.b : section_a.b;
                        section_a.a = section_a.b;
                    }
                }

                polygon_sections[i].erase(std::remove_if(polygon_sections[i].begin(), polygon_sections[i].end(),
                                                         [](const Line &s) { return s.a == s.b; }),
                                          polygon_sections[i].end());
                std::sort(polygon_sections[i].begin(), polygon_sections[i].end(),
                          [](const Line &a, const Line &b) {
                              if (a == b) return false; // Ensure irreflexivity
                              return a.a.y() < b.b.y();
                          });
            }

            // Orca: Reconstruct the polygon from scan sections. At discontinuities and
            // strip starts/ends, use half the scan step for the X offsets; using half an
            // extrusion spacing would overlap the finer strips and distort curved anchors.
            struct TracedPoly
            {
                Points lows;
                Points highs;
            };

            std::vector<TracedPoly> current_traced_polys;
            for (const auto &polygon_slice : polygon_sections) {
                std::unordered_set<const Line *> used_segments;
                for (TracedPoly &traced_poly : current_traced_polys) {
                    auto candidates_begin = std::upper_bound(polygon_slice.begin(), polygon_slice.end(), traced_poly.lows.back(),
                                                             [](const Point &low, const Line &seg) { return seg.b.y() > low.y(); });
                    auto candidates_end   = std::upper_bound(polygon_slice.begin(), polygon_slice.end(), traced_poly.highs.back(),
                                                             [](const Point &high, const Line &seg) { return seg.a.y() > high.y(); });

                    bool segment_added = false;
                    for (auto candidate = candidates_begin; candidate != candidates_end && !segment_added; candidate++) {
                        if (used_segments.find(&(*candidate)) != used_segments.end()) {
                            continue;
                        }

                        if ((traced_poly.lows.back() - candidate->a).cast<double>().squaredNorm() <
                            36.0 * double(bridging_flow.scaled_spacing()) * bridging_flow.scaled_spacing()) {
                            traced_poly.lows.push_back(candidate->a);
                        } else {
                            traced_poly.lows.push_back(traced_poly.lows.back() + Point{scan_spacing / 2, 0});
                            traced_poly.lows.push_back(candidate->a - Point{scan_spacing / 2, 0});
                            traced_poly.lows.push_back(candidate->a);
                        }

                        if ((traced_poly.highs.back() - candidate->b).cast<double>().squaredNorm() <
                            36.0 * double(bridging_flow.scaled_spacing()) * bridging_flow.scaled_spacing()) {
                            traced_poly.highs.push_back(candidate->b);
                        } else {
                            traced_poly.highs.push_back(traced_poly.highs.back() + Point{scan_spacing / 2, 0});
                            traced_poly.highs.push_back(candidate->b - Point{scan_spacing / 2, 0});
                            traced_poly.highs.push_back(candidate->b);
                        }
                        segment_added = true;
                        used_segments.insert(&(*candidate));
                    }

                    if (!segment_added) {
                        // Orca: No section continues this strip; close at its right edge.
                        traced_poly.lows.push_back(traced_poly.lows.back() + Point{scan_spacing / 2, 0});
                        traced_poly.highs.push_back(traced_poly.highs.back() + Point{scan_spacing / 2, 0});
                        Polygon &new_poly = expanded_bridged_area.emplace_back(std::move(traced_poly.lows));
                        new_poly.points.insert(new_poly.points.end(), traced_poly.highs.rbegin(), traced_poly.highs.rend());
                        traced_poly.lows.clear();
                        traced_poly.highs.clear();
                    }
                }

                current_traced_polys.erase(std::remove_if(current_traced_polys.begin(), current_traced_polys.end(),
                                                          [](const TracedPoly &tp) { return tp.lows.empty(); }),
                                           current_traced_polys.end());

                for (const auto &segment : polygon_slice) {
                    if (used_segments.find(&segment) == used_segments.end()) {
                        TracedPoly &new_tp = current_traced_polys.emplace_back();
                        new_tp.lows.push_back(segment.a - Point{scan_spacing / 2, 0});
                        new_tp.lows.push_back(segment.a);
                        new_tp.highs.push_back(segment.b - Point{scan_spacing / 2, 0});
                        new_tp.highs.push_back(segment.b);
                    }
                }
            }

            // add not closed polys
            for (TracedPoly &traced_poly : current_traced_polys) {
                Polygon &new_poly = expanded_bridged_area.emplace_back(std::move(traced_poly.lows));
                new_poly.points.insert(new_poly.points.end(), traced_poly.highs.rbegin(), traced_poly.highs.rend());
            }
            expanded_bridged_area = union_safety_offset(expanded_bridged_area);
        }

        polygons_rotate(expanded_bridged_area, -aligning_angle);
        return expanded_bridged_area;
    };

    tbb::parallel_for(tbb::blocked_range<size_t>(0, clustered_layers_for_threads.size()), [po = static_cast<const PrintObject *>(this),
                                                                                           target_flow_height_factor, &surfaces_by_layer,
                                                                                           &clustered_layers_for_threads,
                                                                                           gather_areas_w_depth, &infill_lines,
                                                                                           determine_bridging_angle,
                                                                                           construct_anchored_polygon](
                                                                                              tbb::blocked_range<size_t> r) {
        PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
        for (size_t cluster_idx = r.begin(); cluster_idx < r.end(); cluster_idx++) {
            for (size_t job_idx = 0; job_idx < clustered_layers_for_threads[cluster_idx].size(); job_idx++) {
                size_t       lidx  = clustered_layers_for_threads[cluster_idx][job_idx];
                const Layer *layer = po->get_layer(lidx);
                // this thread has exclusive access to all surfaces in layers enumerated in
                // clustered_layers_for_threads[cluster_idx]

                // Presort the candidate polygons. This will help choose the same angle for neighbournig surfaces, that
                // would otherwise compete over anchoring sparse infill lines, leaving one area unachored
                std::sort(surfaces_by_layer[lidx].begin(), surfaces_by_layer[lidx].end(),
                          [](const CandidateSurface &left, const CandidateSurface &right) {
                              auto a = get_extents(left.new_polys);
                              auto b = get_extents(right.new_polys);

                              if (a.min.x() == b.min.x()) {
                                  return a.min.y() < b.min.y();
                              };
                              return a.min.x() < b.min.x();
                          });
                if (surfaces_by_layer[lidx].size() > 2) {
                    Vec2d origin = get_extents(surfaces_by_layer[lidx].front().new_polys).max.cast<double>();
                    std::stable_sort(surfaces_by_layer[lidx].begin() + 1, surfaces_by_layer[lidx].end(),
                                     [origin](const CandidateSurface &left, const CandidateSurface &right) {
                                         auto a = get_extents(left.new_polys);
                                         auto b = get_extents(right.new_polys);

                                         return (origin - a.min.cast<double>()).squaredNorm() <
                                                (origin - b.min.cast<double>()).squaredNorm();
                                     });
                }

                // Gather deep infill areas, where thick bridges fit
                coordf_t spacing            = surfaces_by_layer[lidx].front().region->bridging_flow(frSolidInfill, true).scaled_spacing();
                coordf_t target_flow_height = surfaces_by_layer[lidx].front().region->bridging_flow(frSolidInfill, true).height() *
                                              target_flow_height_factor;
                Polygons deep_infill_area = gather_areas_w_depth(po, lidx, target_flow_height);

                {
                    // Now also remove area that has been already filled on lower layers by bridging expansion - For this
                    // reason we did the clustering of layers per thread.
                    Polygons filled_polyons_on_lower_layers;
                    double   bottom_z = layer->print_z - target_flow_height - EPSILON;
                    if (job_idx > 0) {
                        for (int lower_job_idx = job_idx - 1; lower_job_idx >= 0; lower_job_idx--) {
                            size_t       lower_layer_idx = clustered_layers_for_threads[cluster_idx][lower_job_idx];
                            const Layer *lower_layer     = po->get_layer(lower_layer_idx);
                            if (lower_layer->print_z >= bottom_z) {
                                for (const auto &c : surfaces_by_layer[lower_layer_idx]) {
                                    filled_polyons_on_lower_layers.insert(filled_polyons_on_lower_layers.end(), c.new_polys.begin(),
                                                                          c.new_polys.end());
                                }
                            } else {
                                break;
                            }
                        }
                    }
                    deep_infill_area = diff(deep_infill_area, filled_polyons_on_lower_layers);
                }

                deep_infill_area = expand(deep_infill_area, spacing * 1.5);

                // Now gather expansion polygons - internal infill on current layer, from which we can cut off anchors
                Polygons lightning_area;
                Polygons expansion_area;
                Polygons total_fill_area;
                Polygons total_top_area;
                for (const LayerRegion *region : layer->regions()) {
                    Polygons top_polys = to_polygons(region->fill_surfaces.filter_by_types({stTop}));
                    total_top_area.insert(total_top_area.end(), top_polys.begin(), top_polys.end());
                    Polygons internal_polys = to_polygons(region->fill_surfaces.filter_by_types({stInternal, stInternalSolid}));
                    expansion_area.insert(expansion_area.end(), internal_polys.begin(), internal_polys.end());
                    Polygons fill_polys = to_polygons(region->fill_expolygons);
                    total_fill_area.insert(total_fill_area.end(), fill_polys.begin(), fill_polys.end());
                    if (region->region().config().sparse_infill_pattern == ipLightning) {
                        Polygons l = to_polygons(region->fill_surfaces.filter_by_type(stInternal));
                        lightning_area.insert(lightning_area.end(), l.begin(), l.end());
                    }
                }
                total_fill_area   = closing(total_fill_area, float(SCALED_EPSILON));
                expansion_area    = closing(expansion_area, float(SCALED_EPSILON));
                expansion_area    = intersection(expansion_area, deep_infill_area);
                // A bridge reaching into a region of another filament would print that region's area in its own filament.
                std::map<unsigned int, Polygons> fill_area_by_filament;
                for (const LayerRegion *region : layer->regions())
                    append(fill_area_by_filament[region->region().extruder(frSolidInfill)], to_polygons(region->fill_expolygons));
                if (fill_area_by_filament.size() > 1) {
                    for (auto &filament_area : fill_area_by_filament)
                        filament_area.second = closing(filament_area.second, float(SCALED_EPSILON));
                } else
                    fill_area_by_filament.clear();
                // Orca: Preserve the real lower-layer anchors for every candidate in this
                // layer. Replacing this shared set for one pattern also changes later regions,
                // and synthetic straight lines can claim support where no infill is printed.
                const Polylines anchors = intersection_pl(infill_lines[lidx - 1], shrink(expansion_area, spacing));
                Polygons internal_unsupported_area = shrink(deep_infill_area, spacing * 4.5);

#ifdef DEBUG_BRIDGE_OVER_INFILL
                debug_draw(std::to_string(lidx) + "_" + std::to_string(cluster_idx) + "_" + std::to_string(job_idx) + "_" + "_total_area",
                           to_lines(total_fill_area), to_lines(expansion_area), to_lines(deep_infill_area), to_lines(anchors));
#endif

                std::vector<CandidateSurface> expanded_surfaces;
                expanded_surfaces.reserve(surfaces_by_layer[lidx].size());
                // The expanded fill boundary depends only on the bridging flow, and total_fill_area is not
                // modified below, so build it once per spacing rather than once per candidate. A layer split
                // into many candidates (e.g. by colour painting) otherwise repeats a layer-wide offset for each.
                std::map<coord_t, Polylines> boundary_by_spacing;
                // expansion_area is a clean, non-overlapping set, so cutting a bridge out of it only changes the
                // polygons near that bridge. The rest are passed through untouched instead of being fed to Clipper
                // with the whole layer again for every candidate.
                // Not `near`/`far`: the Windows headers still define those as macros, and they expand to
                // nothing, which turns the declaration below into an empty one.
                const auto split_near = [](const Polygons &polys, const BoundingBox &bbox, Polygons &rest) {
                    Polygons nearby;
                    for (const Polygon &p : polys)
                        (get_extents(p).overlap(bbox) ? nearby : rest).emplace_back(p);
                    return nearby;
                };
                for (const CandidateSurface &candidate : surfaces_by_layer[lidx]) {
                    const auto &region_config = candidate.region->region().config();
                    const bool turning_pattern = region_config.sparse_infill_pattern == ipHilbertCurve ||
                                                 region_config.sparse_infill_pattern == ipOctagramSpiral;
                    const Flow &flow              = candidate.region->bridging_flow(frSolidInfill, true);
                    const Polygons expanded_polys = expand(candidate.new_polys, flow.scaled_spacing());
                    // deep_infill_area and internal_unsupported_area cover the whole layer; only their part under
                    // this candidate can change the results, so they are clipped to its box first.
                    ExPolygons bridge_components;
                    if (!expanded_polys.empty())
                        bridge_components = intersection_ex(expanded_polys,
                                                            ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                                                                deep_infill_area, get_extents(expanded_polys).inflated(SCALED_EPSILON)));
                    // Orca: Filter whole bridge areas so their holes remain holes.
                    bridge_components.erase(std::remove_if(bridge_components.begin(), bridge_components.end(),
                                                           [&internal_unsupported_area](const ExPolygon &component) {
                                                               return intersection_ex(component, ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                                                                                                     internal_unsupported_area,
                                                                                                     get_extents(component).inflated(SCALED_EPSILON)))
                                                                   .empty();
                                                           }),
                                            bridge_components.end());
                    Polygons area_to_be_bridge = to_polygons(std::move(bridge_components));

                    if (area_to_be_bridge.empty())
                        continue;

                    // Not split like the cut of expansion_area below: the whole limiting area is grown by 30% of the spacing,
                    // which merges neighbouring polygons, and any of its boundary can anchor the bridge.
                    Polygons limiting_area = union_(area_to_be_bridge, expansion_area);

                    auto boundary_it = boundary_by_spacing.find(flow.scaled_spacing());
                    if (boundary_it == boundary_by_spacing.end())
                        boundary_it = boundary_by_spacing
                                          .emplace(flow.scaled_spacing(), to_polylines(expand(total_fill_area, 1.3f * flow.scaled_spacing())))
                                          .first;
                    Polylines boundary_plines = boundary_it->second;
                    {
                        Polylines limiting_plines = to_polylines(expand(limiting_area, 0.3f * flow.scaled_spacing()));
                        boundary_plines.insert(boundary_plines.end(), limiting_plines.begin(), limiting_plines.end());
                    }

#ifdef DEBUG_BRIDGE_OVER_INFILL
                    int r = rand();
                    debug_draw(std::to_string(lidx) + "_" + std::to_string(cluster_idx) + "_" + std::to_string(job_idx) + "_" +
                                   "_anchors_" + std::to_string(r),
                               to_lines(area_to_be_bridge), to_lines(boundary_plines), to_lines(anchors), to_lines(expansion_area));
#endif

                    double bridging_angle = -1.;
                    if (!anchors.empty() && turning_pattern) {
                        // Orca: Keep adjacent bridges over Hilbert/Octagram aligned despite
                        // their many local turning directions. Use the lower layer's rotation,
                        // since that is the infill supporting the bridge, not the current layer's.
                        for (const LayerRegion *lower_region : layer->lower_layer->regions()) {
                            // Orca: Apply the configured direction only if the same region has
                            // sparse infill below this bridge. A height modifier may put another
                            // pattern underneath, requiring the geometry-based fallback below.
                            if (&lower_region->region() != &candidate.region->region() ||
                                intersection(area_to_be_bridge, to_polygons(lower_region->fill_surfaces.filter_by_type(stInternal))).empty())
                                continue;
                            bridging_angle = calculate_infill_rotation_angle(po, layer->lower_layer->id(), region_config.infill_direction.value,
                                                                            region_config.sparse_infill_rotate_template.value) + 0.5 * PI;
                            // Orca: Apply model alignment as infill generation does, then normalize
                            // the undirected bridge angle to [0, PI), including negative rotations.
                            if (region_config.align_infill_direction_to_model) {
                                const auto &m = po->trafo().matrix();
                                bridging_angle += std::atan2(double(m(1, 0)), double(m(0, 0)));
                            }
                            bridging_angle = std::fmod(bridging_angle, PI);
                            if (bridging_angle < 0.)
                                bridging_angle += PI;
                            break;
                        }
                    }
                    // Orca: A different region below (e.g. a height modifier) needs the actual anchor
                    // directions. When there are no sparse anchors, use the expansion boundaries.
                    if (bridging_angle < 0.)
                        bridging_angle = determine_bridging_angle(area_to_be_bridge, to_lines(anchors.empty() ? boundary_plines : anchors));
                    
                    // Orca: Preserve the user's absolute or relative internal bridge angle
                    // override after automatic direction selection.
                    if (candidate.region->region().config().internal_bridge_angle.value > 0) {
                        const double custom_angle_rad   = Geometry::deg2rad(region_config.internal_bridge_angle.value);
                        if (region_config.relative_bridge_angle.value)
                            bridging_angle += custom_angle_rad;
                        else {
                            bridging_angle = custom_angle_rad;
                            if (region_config.align_infill_direction_to_model) {
                                auto m = po->trafo().matrix();
                                bridging_angle += std::atan2((double)m(1, 0), (double)m(0, 0));
                            }
                        }
                    }

                    // Orca: Changing the bridge direction must not change its physical supports.
                    // Extend to actual sparse infill or the existing boundary anchors, never to
                    // a synthetic grid that merely has the same nominal angle and spacing.
                    boundary_plines.insert(boundary_plines.end(), anchors.begin(), anchors.end());
                    if (!lightning_area.empty() && !intersection(area_to_be_bridge, lightning_area).empty()) {
                        boundary_plines = intersection_pl(boundary_plines, expand(area_to_be_bridge, scale_(10)));
                    }
                    // Orca: Use four samples per extrusion spacing for Hilbert/Octagram so the
                    // reconstructed boundary follows rounded anchors instead of cutting corners.
                    // Keep the original step for other patterns and at least one coordinate unit
                    // after integer division. This changes boundary accuracy, not infill density.
                    const coord_t scan_spacing = std::max(coord_t(1), flow.scaled_spacing() / (turning_pattern ? 4 : 1));
                    Polygons bridging_area = construct_anchored_polygon(area_to_be_bridge, to_lines(boundary_plines), flow, bridging_angle, scan_spacing);

                    // Check collision with other expanded surfaces
                    {
                        bool     reconstruct       = false;
                        Polygons          tmp_expanded_area = expand(bridging_area, 3.0 * flow.scaled_spacing());
                        const BoundingBox tmp_expanded_bbox = get_extents(tmp_expanded_area);
                        for (const CandidateSurface &s : expanded_surfaces) {
                            // Surfaces whose boxes miss each other cannot intersect, which is most pairs on a busy layer.
                            if (get_extents(s.new_polys).overlap(tmp_expanded_bbox) &&
                                !intersection(s.new_polys, tmp_expanded_area).empty()) {
                                bridging_angle = s.bridge_angle;
                                reconstruct    = true;
                                break;
                            }
                        }
                        if (reconstruct) {
                            // Orca: Retain the same sampling accuracy when matching a nearby
                            // bridge's direction; rebuilding must not lose the curved supports.
                            bridging_area = construct_anchored_polygon(area_to_be_bridge, to_lines(boundary_plines), flow, bridging_angle, scan_spacing);
                        }
                    }

                    // Orca: Keep fine details for better anchoring
                    // bridging_area         = opening(bridging_area, flow.scaled_spacing());
                    bridging_area          = opening(bridging_area, flow.scaled_spacing() * 0.75f);
                    bridging_area          = closing(bridging_area, flow.scaled_spacing());
                    // Orca: Opening/closing can pull rounded bridge ends away from their real
                    // supports. Restore those contacts after smoothing, preserving the cleaned
                    // area and the selected angle; do not smooth the restored contacts again.
                    if (turning_pattern && !bridging_area.empty()) {
                        bridging_area = union_(bridging_area, construct_anchored_polygon(bridging_area, to_lines(boundary_plines), flow,
                                                                                       bridging_angle, scan_spacing, true));
                    }
                    // Each of these meets one bridge with the whole layer, so the layer side is first cut down to the
                    // bridge's box (and expansion_area split as above); the result is the same.
                    if (!bridging_area.empty()) {
                        const BoundingBox bridging_bbox = get_extents(bridging_area).inflated(SCALED_EPSILON);
                        bridging_area = intersection(bridging_area, ClipperUtils::clip_clipper_polygons_with_subject_bbox(limiting_area, bridging_bbox));
                        bridging_area = intersection(bridging_area, ClipperUtils::clip_clipper_polygons_with_subject_bbox(total_fill_area, bridging_bbox));
                        if (!fill_area_by_filament.empty())
                            bridging_area = intersection(bridging_area,
                                                         ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                                                             fill_area_by_filament.at(candidate.region->region().extruder(frSolidInfill)), bridging_bbox));
                        bridging_area = diff(bridging_area, ClipperUtils::clip_clipper_polygons_with_subject_bbox(total_top_area, bridging_bbox));
                    }
                    if (!bridging_area.empty()) {
                        Polygons       kept;
                        const Polygons cut = split_near(expansion_area, get_extents(bridging_area).inflated(SCALED_EPSILON), kept);
                        append(kept, diff(cut, bridging_area));
                        expansion_area = std::move(kept);
                    }

#ifdef DEBUG_BRIDGE_OVER_INFILL
                    debug_draw(std::to_string(lidx) + "_" + std::to_string(cluster_idx) + "_" + std::to_string(job_idx) + "_" + "_expanded_bridging" +  std::to_string(r),
                               to_lines(layer->lslices), to_lines(boundary_plines), to_lines(candidate.new_polys), to_lines(bridging_area));
#endif

                    expanded_surfaces.push_back(CandidateSurface(candidate.original_surface, candidate.layer_index, bridging_area,
                                                                 candidate.region, bridging_angle));
                }
                surfaces_by_layer[lidx].swap(expanded_surfaces);
                expanded_surfaces.clear();
            }
        }
    });

    BOOST_LOG_TRIVIAL(info) << "Bridge over infill - Directions and expanded surfaces computed" << log_memory_info();

    tbb::parallel_for(tbb::blocked_range<size_t>(0, this->layers().size()), [po = this, &surfaces_by_layer](tbb::blocked_range<size_t> r) {
        PRINT_OBJECT_TIME_LIMIT_MILLIS(PRINT_OBJECT_TIME_LIMIT_DEFAULT);
        for (size_t lidx = r.begin(); lidx < r.end(); lidx++) {
            if (surfaces_by_layer.find(lidx) == surfaces_by_layer.end() && surfaces_by_layer.find(lidx + 1) == surfaces_by_layer.end())
                continue;
            Layer *layer = po->get_layer(lidx);

            Polygons cut_from_infill{};
            if (surfaces_by_layer.find(lidx) != surfaces_by_layer.end()) {
                for (const auto &surface : surfaces_by_layer.at(lidx)) {
                    cut_from_infill.insert(cut_from_infill.end(), surface.new_polys.begin(), surface.new_polys.end());
                }
            }

            Polygons additional_ensuring_areas{};
            if (surfaces_by_layer.find(lidx + 1) != surfaces_by_layer.end()) {
                for (const auto &surface : surfaces_by_layer.at(lidx + 1)) {
                    auto additional_area = diff(surface.new_polys,
                                                shrink(surface.new_polys, surface.region->flow(frSolidInfill).scaled_spacing()));
                    additional_ensuring_areas.insert(additional_ensuring_areas.end(), additional_area.begin(), additional_area.end());
                }
            }

            for (LayerRegion *region : layer->regions()) {
                Surfaces new_surfaces;

                Polygons near_perimeters = to_polygons(union_safety_offset_ex(to_polygons(region->fill_surfaces.surfaces)));
                near_perimeters          = diff(near_perimeters, shrink(near_perimeters, region->flow(frSolidInfill).scaled_spacing()));
                ExPolygons additional_ensuring = intersection_ex(additional_ensuring_areas, near_perimeters);

                SurfacesPtr internal_infills = region->fill_surfaces.filter_by_type(stInternal);
                ExPolygons new_internal_infills = diff_ex(internal_infills, cut_from_infill);
                new_internal_infills            = diff_ex(new_internal_infills, additional_ensuring);
                for (const ExPolygon &ep : new_internal_infills) {
                    new_surfaces.emplace_back(stInternal, ep);
                }

                SurfacesPtr internal_solids = region->fill_surfaces.filter_by_type(stInternalSolid);
                if (surfaces_by_layer.find(lidx) != surfaces_by_layer.end()) {
                    for (const CandidateSurface &cs : surfaces_by_layer.at(lidx)) {
                        for (const Surface *surface : internal_solids) {
                            if (cs.original_surface == surface) {
                                Surface tmp{*surface, {}};
                                tmp.surface_type = stInternalBridge;
                                tmp.bridge_angle = cs.bridge_angle;
                                for (const ExPolygon &ep : union_ex(cs.new_polys)) {
                                    new_surfaces.emplace_back(tmp, ep);
                                }
                                break;
                            }
                        }
                    }
                }
                ExPolygons new_internal_solids = to_expolygons(internal_solids);
                new_internal_solids.insert(new_internal_solids.end(), additional_ensuring.begin(), additional_ensuring.end());
                new_internal_solids = diff_ex(new_internal_solids, cut_from_infill);
                new_internal_solids = union_safety_offset_ex(new_internal_solids);
                for (const ExPolygon &ep : new_internal_solids) {
                    new_surfaces.emplace_back(stInternalSolid, ep);
                }
                
#ifdef DEBUG_BRIDGE_OVER_INFILL
                debug_draw("Aensuring_" + std::to_string(reinterpret_cast<uint64_t>(&region)), to_polylines(additional_ensuring),
                           to_polylines(near_perimeters), to_polylines(to_polygons(internal_infills)),
                           to_polylines(to_polygons(internal_solids)));
                debug_draw("Aensuring_" + std::to_string(reinterpret_cast<uint64_t>(&region)) + "_new", to_polylines(additional_ensuring),
                           to_polylines(near_perimeters), to_polylines(to_polygons(new_internal_infills)),
                           to_polylines(to_polygons(new_internal_solids)));
#endif

                region->fill_surfaces.remove_types({stInternalSolid, stInternal});
                region->fill_surfaces.append(new_surfaces);
            }
        }
    });
    
    // ======================================================================================================================================
    // === ORCA: Create a second internal bridge layer above the first bridge layer. ========================================================
    // ======================================================================================================================================
    if ( this->m_config.enable_extra_bridge_layer == eblApplyToAll || this->m_config.enable_extra_bridge_layer == eblInternalBridgeOnly) {
        // ORCA: Two-phase to eliminate the same data race as the external-bridge
        // pass in detect_surfaces_type().
        //
        // Phase 1: read-only — for each layer, collect its stInternalBridge polygons and
        // the matching bridge angle into a per-layer cache.
        struct LayerBridgeCache {
            ExPolygons polys;
            double     angle = 0.0;
            float      offset_distance = 0.0f;
            bool       has_bridge = false;
        };
        // Guard against size_t underflow when the object has 0 or 1 layers — there is
        // no "layer above" to receive an extra bridge, so the whole pass is a no-op.
        const size_t last = (this->layers().size() < 2) ? 0 : this->layers().size() - 1;
        std::vector<LayerBridgeCache> caches(this->layers().size());

        tbb::parallel_for( tbb::blocked_range<size_t>(0, last), [this, &caches](const tbb::blocked_range<size_t>& r) {
            for (size_t lidx = r.begin(); lidx < r.end(); ++lidx) {
                Layer* layer = this->get_layer(lidx);
                LayerBridgeCache &cache = caches[lidx];

                if (!layer->regions().empty())
                
                    cache.offset_distance = layer->regions().front()->flow(frSolidInfill).scaled_width();
                for (LayerRegion *region : layer->regions()) {
                    for (const Surface &surf : region->fill_surfaces.surfaces) {
                        if (surf.surface_type == stInternalBridge) {
                            cache.polys.push_back(surf.expolygon);
                            cache.angle = surf.bridge_angle; // last bridge angle on this layer wins, matching prior behaviour
                            cache.has_bridge = true;
                        }
                    }
                }

                if (!cache.has_bridge || cache.polys.empty()) {
                    cache.has_bridge = false;
                    continue;
                }

                // Shrink-expand to remove trivial bridging areas
                cache.polys = offset_ex(shrink_ex(cache.polys, cache.offset_distance), cache.offset_distance);
                if (cache.polys.empty())
                    cache.has_bridge = false;
            }
        });

        // Phase 2: write — each iteration mutates only m_layers[lidx+1]->fill_surfaces and
        // pulls its bridge polygons from the precomputed cache. Different iterations never
        // touch the same fill_surfaces vector, so there is no aliasing between workers.
        tbb::parallel_for( tbb::blocked_range<size_t>(0, last), [this, &caches](const tbb::blocked_range<size_t>& r) {
            for (size_t lidx = r.begin(); lidx < r.end(); ++lidx)
            {
                const LayerBridgeCache &cache = caches[lidx];

                // If no bridging in this layer, continue with the next
                if (!cache.has_bridge || cache.polys.empty())
                    continue;

                // (C) If there is a next layer, identify overlapping stInternal & stInternalSolid areas and convert the overlap to stSecondInternalBridge
                if (lidx + 1 < this->layers().size()) {
                    Layer* next_layer = this->get_layer(lidx + 1);
                    
                    // second bridging angle is 90 degrees offset
                    
                    double bridging_angle_second = cache.angle + M_PI / 2.0;
                    // Union the bridging polygons
                    ExPolygons bridging_union = union_safety_offset_ex(cache.polys);
                    const float offset_distance = cache.offset_distance;

                    for (LayerRegion *next_region : next_layer->regions()) {
                        Surfaces next_new_surfaces;
                        Surfaces keep_surfaces;
                        
                        // 1) Do not modify (keep) anything that isn't stInternal or stInternalSolid
                        for (const Surface &s : next_region->fill_surfaces.surfaces) {
                            if ( (s.surface_type != stInternal) &&  (s.surface_type != stInternalSolid)) {
                                keep_surfaces.push_back(s);
                            }
                        }
                        
                        // 2) For stInternal & stInternalSolid surfaces, check if they overlap bridging_union
                        // 2a) Gather the next internal stInternalSolid surfaces first
                        SurfacesPtr next_internals = next_region->fill_surfaces.filter_by_types({ stInternal, stInternalSolid });
                        
                        // 2b) For every collected next stInternalSolid surface
                        for (const Surface *s : next_internals) {
                            // Intersect it with the current layer bridging polygons
                            ExPolygons overlap = intersection_ex( s->expolygon, bridging_union, ApplySafetyOffset::Yes );
                            
                            // Shrink + expand to remove trivial polygons
                            overlap = offset_ex(shrink_ex(overlap, offset_distance), offset_distance);
                            
                            // Overlapping portion found -> this will become the second internal bridge
                            if (!overlap.empty()) {
                                // Calculate leftover polygons = s->expolygon - bridging_union
                                ExPolygons leftover = diff_ex(s->expolygon, bridging_union, ApplySafetyOffset::Yes);
                                // Shrink + expand to remove trivial polygons
                                leftover = offset_ex(shrink_ex(leftover, offset_distance), offset_distance);
                                // ORCA: solid infill that neither opening keeps would leave a hole. Pieces sharing more than
                                // half a line of edge with the second bridge join it, and the rest are still dropped.
                                if (s->surface_type == stInternalSolid) {
                                    const ExPolygons bridge_grown = offset_ex(overlap, 2.f * float(SCALED_EPSILON));
                                    const double     min_contact  = 0.5 * double(offset_distance) * 2. * SCALED_EPSILON;
                                    for (ExPolygon &ep : diff_ex(diff_ex(s->expolygon, overlap), leftover))
                                        if (area(intersection_ex(ExPolygons{ ep }, bridge_grown)) > min_contact)
                                            overlap.emplace_back(std::move(ep));
                                    overlap = union_ex(overlap);
                                }

                                // Create second bridge surface
                                Surface tmp{*s, {}};
                                tmp.surface_type = stSecondInternalBridge;
                                tmp.bridge_angle = bridging_angle_second;

                                // Insert bridging polygons
                                for (const ExPolygon &ep : overlap) {
                                    next_new_surfaces.emplace_back(tmp, ep);
                                }

                                // Leftover polygons exist. Add them to the new surface maintaining their original attributes
                                if (!leftover.empty()) {
                                    ExPolygons unified_leftover = union_safety_offset_ex(leftover);
                                    for (const ExPolygon &ep : unified_leftover) {
                                        // keep same type / angle as original
                                        Surface leftover_surf{*s, {}};
                                        leftover_surf.surface_type = s->surface_type;
                                        leftover_surf.bridge_angle = s->bridge_angle;
                                        next_new_surfaces.emplace_back(leftover_surf, ep);
                                    }
                                }
                            }
                            else { // No overlapping portion found
                                // keep the surface intact
                                keep_surfaces.push_back(*s);
                            }
                        }
                        
                        // 3) Rebuild next_region surfaces
                        next_region->fill_surfaces.surfaces.clear();
                        next_region->fill_surfaces.append(keep_surfaces);
                        next_region->fill_surfaces.append(next_new_surfaces);
                    } // end for next_layer->regions
                } // end if next layer
            }
        }); // end parallel_for
        
        // =================================================================================================================
        // === ORCA: Interim workaround - for now the new stSecondInternalBridge surfaces are re-classified  ===============
        // === back to an internal bridge. As a starting point, this improves bridging reliability as it extrudes ==========
        // === two external bridge layers. However, TODO: Implement a new surface type throughout the codebase =============
        // =================================================================================================================
        for (size_t lidx = 0; lidx < this->layers().size(); ++lidx) {
            Layer* layer = this->get_layer(lidx);
            for (LayerRegion* region : layer->regions()) {
                for (Surface &surf : region->fill_surfaces.surfaces) {
                    if (surf.surface_type == stSecondInternalBridge) {
                        surf.surface_type = stInternalBridge;
                    }
                }
            }
        }
    }
    // ===========================================================================================
    // === ORCA: End of second bridging pass =====================================================
    // ===========================================================================================

    BOOST_LOG_TRIVIAL(info) << "Bridge over infill - End" << log_memory_info();

} // void PrintObject::bridge_over_infill()

static void clamp_exturder_to_default(ConfigOptionInt &opt, size_t num_extruders)
{
    if (opt.value > (int)num_extruders)
        // assign the default extruder
        opt.value = 1;
}

static void clamp_feature_filament_to_valid(ConfigOptionInt &opt, size_t num_extruders)
{
    if (opt.value <= 0 || opt.value > (int)num_extruders)
        opt.value = 1;
}

PrintObjectConfig PrintObject::object_config_from_model_object(const PrintObjectConfig &default_object_config, const ModelObject &object, size_t num_extruders, std::vector<int>& variant_index)
{
    PrintObjectConfig config = default_object_config;
    {
        DynamicPrintConfig src_normalized(object.config.get());
        src_normalized.normalize_fdm();
        update_static_print_config_from_dynamic(config, src_normalized, variant_index, print_options_with_variant, 1);
    }
    // Clamp invalid extruders to the default extruder (with index 1).
    clamp_exturder_to_default(config.support_filament,           num_extruders);
    clamp_exturder_to_default(config.support_interface_filament, num_extruders);
    if (config.brim_filament_id.value > (int)num_extruders)
        config.brim_filament_id.value = 0;
    return config;
}

const std::string                                                    key_extruder { "extruder" };
static constexpr const std::initializer_list<const std::string_view> keys_extruders {
    "sparse_infill_filament_id"sv,
    "internal_solid_filament_id"sv,
    "top_surface_filament_id"sv,
    "bottom_surface_filament_id"sv,
    "outer_wall_filament_id"sv,
    "inner_wall_filament_id"sv
};

struct FeatureFilamentOverrideMask
{
    bool sparse_infill_filament_id = false;
    bool internal_solid_filament_id  = false;
    bool top_surface_filament_id     = false;
    bool bottom_surface_filament_id  = false;
    bool outer_wall_filament_id    = false;
    bool inner_wall_filament_id    = false;
};

static void apply_to_print_region_config(PrintRegionConfig &out, const DynamicPrintConfig &in, FeatureFilamentOverrideMask &feature_overrides, std::vector<int>& variant_index)
{
    // 1) Explicit feature filament values take precedence over base extruder fallback.
    auto *opt_extruder = in.opt<ConfigOptionInt>(key_extruder);
    int base_extruder = (opt_extruder != nullptr) ? opt_extruder->value : 0;

    // 2) Copy the rest of the values.
    for (auto it = in.cbegin(); it != in.cend(); ++ it)
        if (it->first != key_extruder)
            if (ConfigOption* my_opt = out.option(it->first, false); my_opt != nullptr) {
                if (one_of(it->first, keys_extruders)) {
                    // "Default" (0) clears explicit override for this scope and lets fallback apply.
                    int extruder = static_cast<const ConfigOptionInt*>(it->second.get())->value;
                    if (extruder > 0) {
                        my_opt->setInt(extruder);
                        if (it->first == "sparse_infill_filament_id")
                            feature_overrides.sparse_infill_filament_id = true;
                        else if (it->first == "internal_solid_filament_id")
                            feature_overrides.internal_solid_filament_id = true;
                        else if (it->first == "top_surface_filament_id")
                            feature_overrides.top_surface_filament_id = true;
                        else if (it->first == "bottom_surface_filament_id")
                            feature_overrides.bottom_surface_filament_id = true;
                        else if (it->first == "outer_wall_filament_id")
                            feature_overrides.outer_wall_filament_id = true;
                        else if (it->first == "inner_wall_filament_id")
                            feature_overrides.inner_wall_filament_id = true;
                    } else {
                        if (it->first == "sparse_infill_filament_id")
                            feature_overrides.sparse_infill_filament_id = false;
                        else if (it->first == "internal_solid_filament_id")
                            feature_overrides.internal_solid_filament_id = false;
                        else if (it->first == "top_surface_filament_id")
                            feature_overrides.top_surface_filament_id = false;
                        else if (it->first == "bottom_surface_filament_id")
                            feature_overrides.bottom_surface_filament_id = false;
                        else if (it->first == "outer_wall_filament_id")
                            feature_overrides.outer_wall_filament_id = false;
                        else if (it->first == "inner_wall_filament_id")
                            feature_overrides.inner_wall_filament_id = false;
                    }
                } else {
                    if (*my_opt != *(it->second)) {
                        if (my_opt->is_scalar() || variant_index.empty() || (print_options_with_variant.find(it->first) == print_options_with_variant.end()))
                            my_opt->set(it->second.get());
                            //my_opt->set(it->second.get());
                        else {
                            ConfigOptionVectorBase* opt_vec_src = static_cast<ConfigOptionVectorBase*>(my_opt);
                            const ConfigOptionVectorBase* opt_vec_dest = static_cast<const ConfigOptionVectorBase*>(it->second.get());
                            set_variant_override(*opt_vec_src, *opt_vec_dest, variant_index);
                        }
                    }
                }
            }

    // 3) Apply base extruder only to features that were not explicitly overridden.
    if (base_extruder > 0) {
        if (!feature_overrides.sparse_infill_filament_id)
            out.sparse_infill_filament_id.value = base_extruder;
        if (!feature_overrides.internal_solid_filament_id)
            out.internal_solid_filament_id.value = base_extruder;
        if (!feature_overrides.top_surface_filament_id)
            out.top_surface_filament_id.value = base_extruder;
        if (!feature_overrides.bottom_surface_filament_id)
            out.bottom_surface_filament_id.value = base_extruder;
        if (!feature_overrides.outer_wall_filament_id)
            out.outer_wall_filament_id.value = base_extruder;
        if (!feature_overrides.inner_wall_filament_id)
            out.inner_wall_filament_id.value = base_extruder;
    }
}

PrintRegionConfig region_config_from_model_volume(const PrintRegionConfig &default_or_parent_region_config, const DynamicPrintConfig *layer_range_config, const ModelVolume &volume, size_t num_extruders, std::vector<int>& variant_index)
{
    PrintRegionConfig config = default_or_parent_region_config;
    FeatureFilamentOverrideMask feature_overrides;

    // For model parts, non-zero values coming from the print defaults should stay explicit.
    if (volume.is_model_part()) {
        feature_overrides.sparse_infill_filament_id = (config.sparse_infill_filament_id.value > 0);
        feature_overrides.internal_solid_filament_id  = (config.internal_solid_filament_id.value > 0);
        feature_overrides.top_surface_filament_id     = (config.top_surface_filament_id.value > 0);
        feature_overrides.bottom_surface_filament_id  = (config.bottom_surface_filament_id.value > 0);
        feature_overrides.outer_wall_filament_id    = (config.outer_wall_filament_id.value > 0);
        feature_overrides.inner_wall_filament_id    = (config.inner_wall_filament_id.value > 0);
    }

    if (volume.is_model_part()) {
        // default_or_parent_region_config contains the Print's PrintRegionConfig.
        // Override with ModelObject's PrintRegionConfig values.
        apply_to_print_region_config(config, volume.get_object()->config.get(), feature_overrides, variant_index);
    } else {
        // default_or_parent_region_config contains parent PrintRegion config, which already contains ModelVolume's config.
    }
    apply_to_print_region_config(config, volume.config.get(), feature_overrides, variant_index);
    if (const ModelMaterial* material = volume.material(); material != nullptr)
        apply_to_print_region_config(config, material->config.get(), feature_overrides, variant_index);
    if (layer_range_config != nullptr) {
        // Not applicable to modifiers.
        assert(volume.is_model_part());
        if (const auto *height = layer_range_config->option<ConfigOptionFloat>("layer_height"))
            config.range_base_layer_height.value = height->value;
    	apply_to_print_region_config(config, *layer_range_config, feature_overrides, variant_index);
    }
    // Resolve feature defaults and clamp invalid extruders to index 1.
    clamp_feature_filament_to_valid(config.sparse_infill_filament_id, num_extruders);
    clamp_feature_filament_to_valid(config.outer_wall_filament_id, num_extruders);
    clamp_feature_filament_to_valid(config.inner_wall_filament_id, num_extruders);
    clamp_feature_filament_to_valid(config.internal_solid_filament_id, num_extruders);
    clamp_feature_filament_to_valid(config.top_surface_filament_id, num_extruders);
    clamp_feature_filament_to_valid(config.bottom_surface_filament_id, num_extruders);
    if (config.sparse_infill_density.value < 0.00011f)
        // Switch of infill for very low infill rates, also avoid division by zero in infill generator for these very low rates.
        // See GH issue #5910.
        config.sparse_infill_density.value = 0;
    else
        config.sparse_infill_density.value = std::min(config.sparse_infill_density.value, 100.);
    // None still allows painting, so invalid parameters must disable fuzzy skin outright.
    if (config.fuzzy_skin.value != FuzzySkinType::Disabled_fuzzy && (config.fuzzy_skin_point_distance.value < 0.01 || config.fuzzy_skin_thickness.value < 0.001))
        config.fuzzy_skin.value = FuzzySkinType::Disabled_fuzzy;
    if (config.range_spiral_mode) {
        config.wall_loops.value                   = 1;
        config.alternate_extra_wall.value         = false;
        config.top_shell_layers.value             = 0;
        config.sparse_infill_density.value        = 0;
        // Per-range spiral has no solid floor inside the band (unlike global spiral_mode).
        config.bottom_shell_layers.value          = 0;
    }
    return config;
}

struct POProfiler
{
    uint32_t duration1;
    uint32_t duration2;
};

void PrintObject::generate_support_preview()
{
    POProfiler profiler;

    boost::posix_time::ptime ts1 = boost::posix_time::microsec_clock::local_time();
    this->slice();
    boost::posix_time::ptime ts2 = boost::posix_time::microsec_clock::local_time();
    profiler.duration1 = (ts2 - ts1).total_milliseconds();

    this->generate_support_material();
    boost::posix_time::ptime ts3 = boost::posix_time::microsec_clock::local_time();
    profiler.duration2 = (ts3 - ts2).total_milliseconds();
}

double PrintObject::print_z_max() const
{
    return this->print()->config().belt_printer.value ? m_max_z : scale_(m_slicing_params.object_print_z_max);
}

void PrintObject::update_slicing_parameters()
{
    if (!m_slicing_params.valid) {
        m_slicing_params = this->compute_slicing_parameters(this->print()->single_diameter_layering_nozzle());
        // Prefer the vertex-scan z_shift over the bbox approximation when
        // slice() has already produced one (e.g. this rebuild was triggered
        // by a support-config change, which doesn't move the belt floor).
        if (m_belt_floor_z_shift_cache_valid)
            m_slicing_params.belt_floor_z_shift = m_belt_floor_z_shift_cached;
    }
}

SlicingParameters PrintObject::compute_slicing_parameters(double single_diameter_layering_nozzle) const
{
    // Orca: updated function call for XYZ shrinkage compensation
    SlicingParameters m_slicing_params;
    {
          coordf_t object_height = this->model_object()->max_z();
          BeltTransformPipeline::BeltFloorParams belt_floor;
          const auto &pcfg = this->print()->config();
          const Vec3d shrinkage_compensation = this->print()->shrinkage_compensation();
          if (pcfg.belt_printer.value) {
              // The box of the mesh in the frame it is sliced in: XY centred and Z as
              // placed on the bed (trafo_centered()).  raw_bounding_box() has the
              // instance's Z offset removed, and the belt floor is not invariant to a
              // Z shift (a point's z and the floor under it move in opposite
              // directions under the rotation), so an offset box under-estimates the
              // height by twice the shift and the layers stop part way up the object.
              BoundingBoxf3     bb;
              const Transform3d trafo = this->trafo_centered();
              for (const ModelVolume *v : this->model_object()->volumes)
                  if (v->is_model_part())
                      bb.merge(v->mesh().transformed_bounding_box(trafo * v->get_matrix()));
              // trafo() already carries the shrinkage compensation, so the belt height is
              // compensated, while create_from_config() expects object_height without it.
              auto hr = BeltTransformPipeline::compute_belt_height_and_floor(pcfg, bb, object_height * shrinkage_compensation.z());
              object_height = hr.object_height / shrinkage_compensation.z();
              belt_floor    = hr.floor_params;
          }
          // Multi-diameter mode, as Bambu Studio: a plate printing with one diameter only stacks that nozzle's band
          // of grid steps into one sliced layer, which is the height the merge would have given every band.
          const DynamicPrintConfig &full_config = this->print()->full_print_config();
          int multiplier = 1;
          if (single_diameter_layering_nozzle > EPSILON)
              multiplier = int(adaptive_layer_band_size(single_diameter_layering_nozzle, layer_grid_nozzle_diameter(full_config),
                  m_config.layer_height.value / double(std::max(1, layer_grid_subdivision(full_config)))));
          m_slicing_params = SlicingParameters::create_from_config(pcfg, m_config, object_height,
                                                                   this->object_extruders(), shrinkage_compensation,
                                                                   0,
                                                                   primary_nozzle_diameter(full_config),
                                                                   multiplier, single_diameter_layering_nozzle);
          // Populate belt floor parameters into slicing params for support clipping.
          m_slicing_params.belt_floor_shear_factor = belt_floor.shear_factor;
          m_slicing_params.belt_floor_from_axis    = belt_floor.from_axis;
          m_slicing_params.belt_floor_z_shift     = belt_floor.z_shift;
      }
      return m_slicing_params;
}

// Orca: XYZ shrinkage compensation has introduced the const Vec3d &object_shrinkage_compensation parameter to the function below
SlicingParameters PrintObject::slicing_parameters(const DynamicPrintConfig &full_config, const ModelObject &model_object, float object_max_z, const Vec3d &object_shrinkage_compensation, std::vector<int> variant_index)
{
	PrintConfig         print_config;
	PrintObjectConfig   object_config;
	PrintRegionConfig   default_region_config;
	print_config.apply(full_config, true);
	object_config.apply(full_config, true);
	default_region_config.apply(full_config, true);
    // BBS
	size_t              filament_extruders = print_config.filament_diameter.size();
	object_config = object_config_from_model_object(object_config, model_object, filament_extruders, variant_index);

	std::vector<unsigned int> object_extruders;
	for (const ModelVolume* model_volume : model_object.volumes)
		if (model_volume->is_model_part()) {
			PrintRegion::collect_object_printing_extruders(
				print_config,
				region_config_from_model_volume(default_region_config, nullptr, *model_volume, filament_extruders, variant_index),
                object_config.brim_type != btNoBrim && object_config.brim_width > 0.,
				object_extruders);
			for (const std::pair<const t_layer_height_range, ModelConfig> &range_and_config : model_object.layer_config_ranges)
				if (range_and_config.second.has("outer_wall_filament_id") ||
					range_and_config.second.has("inner_wall_filament_id") ||
					range_and_config.second.has("sparse_infill_filament_id") ||
					range_and_config.second.has("internal_solid_filament_id") ||
					range_and_config.second.has("top_surface_filament_id") ||
					range_and_config.second.has("bottom_surface_filament_id"))
					PrintRegion::collect_object_printing_extruders(
						print_config,
						region_config_from_model_volume(default_region_config, &range_and_config.second.get(), *model_volume, filament_extruders, variant_index),
                        object_config.brim_type != btNoBrim && object_config.brim_width > 0.,
						object_extruders);
		}
    sort_remove_duplicates(object_extruders);
    //FIXME add painting extruders

    BeltTransformPipeline::BeltFloorParams belt_floor;
    if (object_max_z <= 0.f) {
        BoundingBoxf3 bb = model_object.raw_bounding_box();
        object_max_z = (float)bb.size().z();
        if (print_config.belt_printer.value) {
            // Z as placed on the bed, XY around the instance origin: the belt floor
            // depends on where the box sits in Z (see update_slicing_parameters()).
            if (! model_object.instances.empty()) {
                bb = model_object.instance_bounding_box(0, false);
                const Vec3d off = model_object.instances.front()->get_offset();
                bb.translate(-off.x(), -off.y(), 0.);
            }
            auto hr = BeltTransformPipeline::compute_belt_height_and_floor(print_config, bb, object_max_z);
            object_max_z = (float)hr.object_height;
            belt_floor   = hr.floor_params;
        }
    }
    // Multi-diameter mode, as Bambu Studio 2.9.2: the interactive variable layer height editor works with the heights
    // the preset is authored in. The slicing parameters of the PrintObject lay them on the grid of the plate.
    print_config.multi_nozzle_diameter_mode.value = false;
    SlicingParameters params = SlicingParameters::create_from_config(print_config, object_config, object_max_z, object_extruders, object_shrinkage_compensation);
    params.belt_floor_shear_factor = belt_floor.shear_factor;
    params.belt_floor_from_axis    = belt_floor.from_axis;
    params.belt_floor_z_shift     = belt_floor.z_shift;
    return params;
}

// returns 0-based indices of extruders used to print the object (without brim, support and other helper extrusions)
std::vector<unsigned int> PrintObject::object_extruders() const
{
    std::vector<unsigned int> extruders;
    extruders.reserve(this->all_regions().size() * 3);

    //Orca: Collect extruders from all regions.
    for (const PrintRegion &region : this->all_regions())
        region.collect_object_printing_extruders(*this->print(), extruders);

    const ModelObject* mo = this->model_object();
    for (const ModelVolume* mv : mo->volumes) {
        std::vector<int> volume_extruders = mv->get_extruders();
        for (int extruder : volume_extruders) {
            assert(extruder > 0);
            extruders.push_back(extruder - 1);
        }
    }
    sort_remove_duplicates(extruders);
    return extruders;
}

std::vector<unsigned int> PrintObject::printing_extruders() const
{
    std::vector<unsigned int> extruders = object_extruders();
    const size_t filament_count = print()->config().filament_diameter.size();
    auto append_fixed_filament = [&](const int filament_id) {
        if (filament_id > 0)
            extruders.emplace_back(std::min<size_t>(size_t(filament_id - 1), filament_count > 0 ? filament_count - 1 : 0));
    };
    if (has_support_material()) {
        append_fixed_filament(config().support_filament.value);
        append_fixed_filament(config().support_interface_filament.value);
    }
    if ((has_brim() && !print()->config().belt_printer.value) || has_belt_brim())
        append_fixed_filament(config().brim_filament_id.value);
    if (extruders.empty())
        extruders.emplace_back(0);
    sort_remove_duplicates(extruders);
    return extruders;
}

bool PrintObject::update_layer_height_profile(const ModelObject &model_object, const SlicingParameters &slicing_parameters, std::vector<coordf_t> &layer_height_profile)
{
    bool updated = false;

    if (layer_height_profile.empty()) {
        // use the constructor because the assignement is crashing on ASAN OsX
        layer_height_profile = std::vector<coordf_t>(model_object.layer_height_profile.get());
        // Multi-diameter mode, as Bambu Studio 2.9.2: the profile is authored for the preset nozzle and scaled like
        // the layer height. Two nozzle diameters on the plate lay it on the fine grid, one nozzle diameter scales it
        // by the ratio of the nozzle's band to the authored height.
        if (slicing_parameters.layer_grid_subdivision != 1 || slicing_parameters.layer_grid_multiplier != 1)
            for (size_t i = 1; i < layer_height_profile.size(); i += 2)
                layer_height_profile[i] = slicing_parameters.to_base_layer_height(layer_height_profile[i]);
//        layer_height_profile = model_object.layer_height_profile;
        // The layer height returned is sampled with high density for the UI layer height painting
        // and smoothing tool to work.
        updated = true;
    }

    // Verify the layer_height_profile.
    if (!layer_height_profile.empty() &&
        // Must not be of even length.
        ((layer_height_profile.size() & 1) != 0 ||
            // Last entry must be at the top of the object.
            std::abs(layer_height_profile[layer_height_profile.size() - 2] - slicing_parameters.object_print_z_uncompensated_max + slicing_parameters.object_print_z_min) > 1e-3))
        layer_height_profile.clear();

    if (layer_height_profile.empty() || layer_height_profile[1] != slicing_parameters.first_object_layer_height) {
        //layer_height_profile = layer_height_profile_adaptive(slicing_parameters, model_object.layer_config_ranges, model_object.volumes);
        layer_height_profile = slicing_parameters.use_extruder_layer_heights ?
            layer_height_profile_from_ranges(slicing_parameters, {}) :
            layer_height_profile_from_ranges(slicing_parameters, model_object.layer_config_ranges);
        // The layer height profile is already compressed.
        updated = true;
    }

    return updated;
}
//BBS:
void PrintObject::get_certain_layers(float start, float end, std::vector<LayerPtrs> &out, std::vector<BoundingBox> &boundingbox_objects)
{
    BoundingBox temp;
    LayerPtrs   out_temp;
    for (const auto &layer : layers()) {
        if (layer->print_z < start) continue;

        if (layer->print_z > end + EPSILON) break;
        temp.merge(layer->loverhangs_bbox);
        out_temp.emplace_back(layer);
    }
    boundingbox_objects.emplace_back(std::move(temp));
    out.emplace_back(std::move(out_temp));
};

Points PrintObject::get_instances_shift_without_plate_offset() const
{
    Points out;
    out.reserve(m_instances.size());
    for (const auto& instance : m_instances)
        out.push_back(instance.shift_without_plate_offset());

    return out;
}

// Only active if config->infill_only_where_needed. This step trims the sparse infill,
// so it acts as an internal support. It maintains all other infill types intact.
// Here the internal surfaces and perimeters have to be supported by the sparse infill.
//FIXME The surfaces are supported by a sparse infill, but the sparse infill is only as large as the area to support.
// Likely the sparse infill will not be anchored correctly, so it will not work as intended.
// Also one wishes the perimeters to be supported by a full infill.
// Idempotence of this method is guaranteed by the fact that we don't remove things from
// fill_surfaces but we only turn them into VOID surfaces, thus preserving the boundaries.
void PrintObject::clip_fill_surfaces()
{
    if (! PrintObject::infill_only_where_needed)
        return;
    bool has_infill = false;
    for (size_t i = 0; i < this->num_printing_regions(); ++ i)
        if (this->printing_region(i).config().sparse_infill_density > 0) {
            has_infill = true;
            break;
        }
    if (! has_infill)
        return;

    // We only want infill under ceilings; this is almost like an
    // internal support material.
    // Proceed top-down, skipping the bottom layer.
    Polygons upper_internal;
    for (int layer_id = int(m_layers.size()) - 1; layer_id > 0; -- layer_id) {
        Layer *layer       = m_layers[layer_id];
        Layer *lower_layer = m_layers[layer_id - 1];
        // Detect things that we need to support.
        // Cummulative fill surfaces.
        Polygons fill_surfaces;
        // Solid surfaces to be supported.
        Polygons overhangs;
        for (const LayerRegion *layerm : layer->m_regions)
            for (const Surface &surface : layerm->fill_surfaces.surfaces) {
                Polygons polygons = to_polygons(surface.expolygon);
                if (surface.is_solid())
                    polygons_append(overhangs, polygons);
                polygons_append(fill_surfaces, std::move(polygons));
            }
        Polygons lower_layer_fill_surfaces;
        Polygons lower_layer_internal_surfaces;
        for (const LayerRegion *layerm : lower_layer->m_regions)
            for (const Surface &surface : layerm->fill_surfaces.surfaces) {
                Polygons polygons = to_polygons(surface.expolygon);
                if (surface.surface_type == stInternal || surface.surface_type == stInternalVoid)
                    polygons_append(lower_layer_internal_surfaces, polygons);
                polygons_append(lower_layer_fill_surfaces, std::move(polygons));
            }
        // We also need to support perimeters when there's at least one full unsupported loop
        {
            // Get perimeters area as the difference between slices and fill_surfaces
            // Only consider the area that is not supported by lower perimeters
            Polygons perimeters = intersection(diff(layer->lslices, fill_surfaces), lower_layer_fill_surfaces);
            // Only consider perimeter areas that are at least one extrusion width thick.
            //FIXME Offset2 eats out from both sides, while the perimeters are create outside in.
            //Should the pw not be half of the current value?
            float pw = FLT_MAX;
            for (const LayerRegion *layerm : layer->m_regions)
                pw = std::min(pw, (float)layerm->flow(frPerimeter).scaled_width());
            // Append such thick perimeters to the areas that need support
            polygons_append(overhangs, opening(perimeters, pw));
        }
        // Merge the new overhangs, find new internal infill.
        polygons_append(upper_internal, std::move(overhangs));
        const auto closing_radius = scaled<float>(2.f);
        upper_internal = intersection(
            // Regularize the overhang regions, so that the infill areas will not become excessively jagged.
            smooth_outward(
                closing(upper_internal, closing_radius, jtSquare, 0.),
                scaled<coord_t>(0.1)),
            lower_layer_internal_surfaces);
        // Apply new internal infill to regions.
        for (LayerRegion *layerm : lower_layer->m_regions) {
            if (layerm->region().config().sparse_infill_density.value == 0)
                continue;
            Polygons internal;
            for (Surface &surface : layerm->fill_surfaces.surfaces)
                if (surface.surface_type == stInternal || surface.surface_type == stInternalVoid)
                    polygons_append(internal, std::move(surface.expolygon));
            layerm->fill_surfaces.remove_types({ stInternal, stInternalVoid });
            layerm->fill_surfaces.append(intersection_ex(internal, upper_internal, ApplySafetyOffset::Yes), stInternal);
            layerm->fill_surfaces.append(diff_ex        (internal, upper_internal, ApplySafetyOffset::Yes), stInternalVoid);
            // If there are voids it means that our internal infill is not adjacent to
            // perimeters. In this case it would be nice to add a loop around infill to
            // make it more robust and nicer. TODO.
#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
            layerm->export_region_fill_surfaces_to_svg_debug("6_clip_fill_surfaces");
#endif
        }
        m_print->throw_if_canceled();
    }
}

void PrintObject::discover_horizontal_shells()
{
    BOOST_LOG_TRIVIAL(trace) << "discover_horizontal_shells()";

    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id) {
        for (size_t i = 0; i < m_layers.size(); ++ i) {
            m_print->throw_if_canceled();
            Layer 					*layer  = m_layers[i];
            LayerRegion             *layerm = layer->regions()[region_id];
            const PrintRegionConfig &region_config = layerm->region().config();

            if (!region_config.extra_solid_infills.value.empty() &&
                check_layer_id_pattern(region_config.extra_solid_infills.value, i)) {
                // Insert a solid internal layer. Mark stInternal surfaces as stInternalSolid.
                for (Surface& surface : layerm->fill_surfaces.surfaces)
                    if (surface.surface_type == stInternal)
                        surface.surface_type = stInternalSolid;
            }

            // If ensure_vertical_shell_thickness, then the rest has already been performed by discover_vertical_shells().
            if (region_config.ensure_vertical_shell_thickness.value == evstAll)
                continue;

            coordf_t print_z  = layer->print_z;
            coordf_t bottom_z = layer->bottom_z();
            for (size_t idx_surface_type = 0; idx_surface_type < 3; ++ idx_surface_type) {
                m_print->throw_if_canceled();
                SurfaceType type = (idx_surface_type == 0) ? stTop : (idx_surface_type == 1) ? stBottom : stBottomBridge;
                const EffectiveShellParameters top_shell    = effective_top_shell_parameters(*this, region_config, m_slicing_params.layer_height);
                const EffectiveShellParameters bottom_shell = effective_bottom_shell_parameters(*this, region_config, m_slicing_params.layer_height);
                int num_solid_layers = (type == stTop) ? top_shell.layers : bottom_shell.layers;
                if (num_solid_layers == 0)
                	continue;
                // Find slices of current type for current layer.
                // Use slices instead of fill_surfaces, because they also include the perimeter area,
                // which needs to be propagated in shells; we need to grow slices like we did for
                // fill_surfaces though. Using both ungrown slices and grown fill_surfaces will
                // not work in some situations, as there won't be any grown region in the perimeter
                // area (this was seen in a model where the top layer had one extra perimeter, thus
                // its fill_surfaces were thinner than the lower layer's infill), however it's the best
                // solution so far. Growing the external slices by EXTERNAL_INFILL_MARGIN will put
                // too much solid infill inside nearly-vertical slopes.

                // Surfaces including the area of perimeters. Everything, that is visible from the top / bottom
                // (not covered by a layer above / below).
                // This does not contain the areas covered by perimeters!
                Polygons solid;
                for (const Surface &surface : layerm->slices.surfaces)
                    if (surface.surface_type == type)
                        polygons_append(solid, to_polygons(surface.expolygon));
                // Infill areas (slices without the perimeters).
                for (const Surface &surface : layerm->fill_surfaces.surfaces)
                    if (surface.surface_type == type)
                        polygons_append(solid, to_polygons(surface.expolygon));
                if (solid.empty())
                    continue;
//                Slic3r::debugf "Layer %d has %s surfaces\n", $i, ($type == stTop) ? 'top' : 'bottom';

                // Scatter top / bottom regions to other layers. Scattering process is inherently serial, it is difficult to parallelize without locking.
                for (int n = (type == stTop) ? int(i) - 1 : int(i) + 1;
                	(type == stTop) ?
                		(n >= 0                   && (int(i) - n < num_solid_layers ||
                								 	  print_z - m_layers[n]->print_z < top_shell.thickness - EPSILON)) :
                		(n < int(m_layers.size()) && (n - int(i) < num_solid_layers ||
                									  m_layers[n]->bottom_z() - bottom_z < bottom_shell.thickness - EPSILON));
                	(type == stTop) ? -- n : ++ n)
                {
//                    Slic3r::debugf "  looking for neighbors on layer %d...\n", $n;
                    // Reference to the lower layer of a TOP surface, or an upper layer of a BOTTOM surface.
                    LayerRegion *neighbor_layerm = m_layers[n]->regions()[region_id];

                    // find intersection between neighbor and current layer's surfaces
                    // intersections have contours and holes
                    // we update $solid so that we limit the next neighbor layer to the areas that were
                    // found on this one - in other words, solid shells on one layer (for a given external surface)
                    // are always a subset of the shells found on the previous shell layer
                    // this approach allows for DWIM in hollow sloping vases, where we want bottom
                    // shells to be generated in the base but not in the walls (where there are many
                    // narrow bottom surfaces): reassigning $solid will consider the 'shadow' of the
                    // upper perimeter as an obstacle and shell will not be propagated to more upper layers
                    //FIXME How does it work for stInternalBRIDGE? This is set for sparse infill. Likely this does not work.
                    Polygons new_internal_solid;
                    {
                        Polygons internal;
                        for (const Surface &surface : neighbor_layerm->fill_surfaces.surfaces)
                            if (surface.surface_type == stInternal || surface.surface_type == stInternalSolid)
                                polygons_append(internal, to_polygons(surface.expolygon));
                        new_internal_solid = intersection(solid, internal, ApplySafetyOffset::Yes);
                    }
                    if (new_internal_solid.empty()) {
                        // No internal solid needed on this layer. In order to decide whether to continue
                        // searching on the next neighbor (thus enforcing the configured number of solid
                        // layers, use different strategies according to configured infill density:
                        
                        // Orca: Also use the same strategy if the user has selected to further reduce
                        // the amount of solid infill on walls.
                        if (region_config.sparse_infill_density.value == 0 || region_config.ensure_vertical_shell_thickness.value == evstCriticalOnly || region_config.ensure_vertical_shell_thickness.value == evstNone) {
                            // If user expects the object to be void (for example a hollow sloping vase),
                            // don't continue the search. In this case, we only generate the external solid
                            // shell if the object would otherwise show a hole (gap between perimeters of
                            // the two layers), and internal solid shells are a subset of the shells found
                            // on each previous layer.
                            goto EXTERNAL;
                        } else {
                            // If we have internal infill, we can generate internal solid shells freely.
                            continue;
                        }
                    }

                    float factor = 0.0f;
                    if (region_config.sparse_infill_density.value == 0)
                        factor = 1.0f;
                    else if (region_config.ensure_vertical_shell_thickness.value == evstNone)
                        factor = 0.5f;
                    else if (region_config.ensure_vertical_shell_thickness.value == evstCriticalOnly)
                        factor = 0.2f;
                    if (factor > 0.0f) {
                        // if we're printing a hollow object we discard any solid shell thinner
                        // than a perimeter width, since it's probably just crossing a sloping wall
                        // and it's not wanted in a hollow print even if it would make sense when
                        // obeying the solid shell count option strictly (DWIM!)

                        // Orca: Also use the same strategy if the user has selected to reduce
                        // the amount of solid infill on walls. However reduce the margin to 20% overhang
                        // as we want to generate infill on sloped vertical surfaces but still keep a small amount of
                        // filtering. This is an arbitrary value to make this option safe
                        // by ensuring that top surfaces, especially slanted ones dont go **completely** unsupported
                        // especially when using single perimeter top layers.
                        float    margin     = float(neighbor_layerm->flow(frExternalPerimeter).scaled_width()) * factor;
                        Polygons too_narrow = diff(new_internal_solid,
                                                   opening(new_internal_solid, margin, margin + ClipperSafetyOffset, jtMiter, 5));
                        // Trim the regularized region by the original region.
                        if (!too_narrow.empty())
                            new_internal_solid = solid = diff(new_internal_solid, too_narrow);
                    }

                    // make sure the new internal solid is wide enough, as it might get collapsed
                    // when spacing is added in Fill.pm
                    {
                        //FIXME Vojtech: Disable this and you will be sorry.
                        float margin = (region_config.ensure_vertical_shell_thickness.value != evstNone ? 3.f : 1.0f) * layerm->flow(frSolidInfill).scaled_width(); // require at least this size
                        // we use a higher miterLimit here to handle areas with acute angles
                        // in those cases, the default miterLimit would cut the corner and we'd
                        // get a triangle in $too_narrow; if we grow it below then the shell
                        // would have a different shape from the external surface and we'd still
                        // have the same angle, so the next shell would be grown even more and so on.
                        Polygons too_narrow = diff(
                            new_internal_solid,
                            opening(new_internal_solid, margin, margin + ClipperSafetyOffset, jtMiter, 5));
                        if (! too_narrow.empty()) {
                            // grow the collapsing parts and add the extra area to  the neighbor layer
                            // as well as to our original surfaces so that we support this
                            // additional area in the next shell too
                            // make sure our grown surfaces don't exceed the fill area
                            Polygons internal;
                            for (const Surface &surface : neighbor_layerm->fill_surfaces.surfaces)
                                if (surface.is_internal() && !surface.is_bridge())
                                    polygons_append(internal, to_polygons(surface.expolygon));
                            polygons_append(new_internal_solid,
                                intersection(
                                    expand(too_narrow, +margin),
                                    // Discard bridges as they are grown for anchoring and we can't
                                    // remove such anchors. (This may happen when a bridge is being
                                    // anchored onto a wall where little space remains after the bridge
                                    // is grown, and that little space is an internal solid shell so
                                    // it triggers this too_narrow logic.)
                                    internal));
                            // solid = new_internal_solid;
                        }
                    }

                    // internal-solid are the union of the existing internal-solid surfaces
                    // and new ones
                    SurfaceCollection backup = std::move(neighbor_layerm->fill_surfaces);
                    polygons_append(new_internal_solid, to_polygons(backup.filter_by_type(stInternalSolid)));
                    ExPolygons internal_solid = union_ex(new_internal_solid);
                    // assign new internal-solid surfaces to layer
                    neighbor_layerm->fill_surfaces.set(internal_solid, stInternalSolid);
                    // subtract intersections from layer surfaces to get resulting internal surfaces
                    Polygons polygons_internal = to_polygons(std::move(internal_solid));
                    ExPolygons internal = diff_ex(backup.filter_by_type(stInternal), polygons_internal, ApplySafetyOffset::Yes);
                    // assign resulting internal surfaces to layer
                    neighbor_layerm->fill_surfaces.append(internal, stInternal);
                    polygons_append(polygons_internal, to_polygons(std::move(internal)));
                    // assign top and bottom surfaces to layer
                    backup.keep_types({ stTop, stBottom, stBottomBridge });
                    std::vector<SurfacesPtr> top_bottom_groups;
                    backup.group(&top_bottom_groups);
                    for (SurfacesPtr &group : top_bottom_groups)
                        neighbor_layerm->fill_surfaces.append(
                            diff_ex(group, polygons_internal),
                            // Use an existing surface as a template, it carries the bridge angle etc.
                            *group.front());
                }
		EXTERNAL:;
            } // foreach type (stTop, stBottom, stBottomBridge)
        } // for each layer
    }     // for each region

#ifdef SLIC3R_DEBUG_SLICE_PROCESSING
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++region_id) {
        for (const Layer *layer : m_layers) {
            const LayerRegion *layerm = layer->m_regions[region_id];
            layerm->export_region_slices_to_svg_debug("5_discover_horizontal_shells");
            layerm->export_region_fill_surfaces_to_svg_debug("5_discover_horizontal_shells");
        } // for each layer
    }     // for each region
#endif    /* SLIC3R_DEBUG_SLICE_PROCESSING */
} // void PrintObject::discover_horizontal_shells()

// Ported from Bambu Studio 2.9.2 (PrintObject.cpp): the multi-diameter adaptive layer merge planner.
// The diameter every band size is measured against: the nozzle the layer grid resolves, i.e. the 0.2 in
// multi-diameter mode, whatever nozzles are mounted or used. SlicingParameters divided the preset's
// layer height down to that nozzle's step, so each nozzle covers diameter/reference of those steps. The
// reference is deliberately not the preset diameter (the preset may be a coarse one) and not the finest
// nozzle in use either: the latter would rescale the grid whenever the finest one is absent, so a 0.4 + 0.8
// plate would call 0.4 the reference and leave 0.4 printing single steps of a grid built for the 0.2.
static double band_reference_nozzle(const PrintObject &object)
{
    const double primary = layer_grid_nozzle_diameter(object.print()->full_print_config());
    if (primary > EPSILON)
        return primary;
    // No printer preset to read the variant from. Fall back to the finest nozzle laying material down.
    const PrintConfig &print_config = object.print()->config();
    double             min_nozzle   = 0.;
    for (size_t region_id = 0; region_id < object.num_printing_regions(); ++ region_id) {
        bool prints_anything = false;
        for (const Layer *layer : object.layers())
            if (! layer->get_region(int(region_id))->raw_slices.empty()) {
                prints_anything = true;
                break;
            }
        if (! prints_anything)
            continue;
        const double nozzle = nozzle_diameter_for_filament(
            print_config, (unsigned int) object.printing_region(region_id).config().outer_wall_filament_id.value);
        if (nozzle > EPSILON && (min_nozzle <= EPSILON || nozzle < min_nozzle))
            min_nozzle = nozzle;
    }
    return min_nozzle;
}

// Decide which layers each wall region keeps. The object is sliced at the layer height of the smallest
// nozzle of the print; a larger nozzle then keeps one contour out of every band and drops the ones below
// it, instead of merging them into it. Bands are a global grid shared by every region using the same
// diameter, so two such regions never straddle each other's band boundaries.
void PrintObject::compute_adaptive_merge_groups()
{
    for (Layer *layer : m_layers)
        for (LayerRegion *layerm : layer->regions())
            layerm->adaptive_merge_patches.clear();

    // Only meaningful when different nozzle diameters are present.
    if (! this->print()->uses_multiple_nozzle_diameters())
        return;

    const PrintConfig &print_config = this->print()->config();
    const size_t       region_count = this->num_printing_regions();
    const size_t       layer_count  = m_layers.size();
    if (region_count == 0 || layer_count < 2)
        return;

    std::vector<double> layer_heights;
    layer_heights.reserve(layer_count);
    for (const Layer *layer : m_layers)
        layer_heights.emplace_back(layer->height);

    std::vector<double> region_nozzles(region_count, 0.);
    for (size_t region_id = 0; region_id < region_count; ++ region_id) {
        const PrintRegionConfig &config = this->printing_region(region_id).config();
        const unsigned int filament = (unsigned int) config.outer_wall_filament_id.value;
        region_nozzles[region_id] = nozzle_diameter_for_filament(print_config, filament);
    }
    const double min_nozzle = band_reference_nozzle(*this);
    if (min_nozzle <= EPSILON)
        return;

    // A colour transition changes ownership inside a band, not the nozzle's Z ladder. The normalization
    // pass has already aligned painted ownership to each band's anchor contour.
    const std::vector<uint8_t> band_tops;

    BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] layers=" << layer_count << " min_nozzle=" << min_nozzle
                             << " band_tops=none (fixed nozzle ladders)";

    // Plan every region on the fixed ladder shared by its nozzle diameter, then arbitrate the resulting
    // slabs from bottom to top. Colours never create a new ladder phase.
    struct MergeEvent {
        size_t                   region_id;
        double                   nozzle;
        AdaptiveLayerHeightRange range;
        AdaptiveLayerBand        band;
        size_t                    source_bottom_idx;
        bool                      merged;
    };
    std::vector<MergeEvent> events;
    auto span_height = [&layer_heights](size_t bottom_idx, size_t top_idx) {
        double height = 0.;
        for (size_t layer_idx = bottom_idx; layer_idx <= top_idx; ++ layer_idx)
            height += layer_heights[layer_idx];
        return height;
    };
    // Keep the previous slab's floor and the tail's top fixed. Borrow only enough steps from the
    // previous slab to make the tail printable, e.g. 0.5 + 0.1 becomes 0.4 + 0.2 for a 0.8 nozzle.
    // Callers try this only once growing a neighbour inside the preferred window has failed.
    // A slab resting on the bed belongs to the first band, whose height is fixed; it never donates steps.
    auto split_before_tail = [&](size_t bottom_idx, size_t previous_top_idx, size_t tail_top_idx,
                                 const AdaptiveLayerHeightRange &range, size_t &split_top_idx) {
        if (bottom_idx == 0 || bottom_idx >= previous_top_idx || previous_top_idx >= tail_top_idx)
            return false;
        double tail_height = span_height(previous_top_idx + 1, tail_top_idx);
        if (tail_height >= range.min_height - EPSILON)
            return false;
        size_t tail_bottom_idx = previous_top_idx + 1;
        while (tail_bottom_idx > bottom_idx && tail_height < range.min_height - EPSILON)
            tail_height += layer_heights[-- tail_bottom_idx];
        if (tail_bottom_idx == bottom_idx || ! range.contains(tail_height) ||
            ! range.contains(span_height(bottom_idx, tail_bottom_idx - 1)))
            return false;
        split_top_idx = tail_bottom_idx - 1;
        return true;
    };
    // A run of steps a region owns that no band of its nozzle could take. It is carried to the end of
    // planning as an explicit record instead of being suppressed right away, because absorbing it needs to
    // know the space the other nozzles occupy. Recovering it afterwards by subtracting the planned
    // extrusions from the raw slices would also report the hairline by which every step inside a band
    // differs from that band's anchor contour, and those hairlines are not holes.
    struct PendingOrphan {
        size_t                   region_id;
        AdaptiveLayerHeightRange range;
        // The relaxed ceiling, 1.0D. Passing the preferred 0.7D is the last resort before giving the run away.
        double                   max_height;
        size_t                   bottom_idx;
        size_t                   top_idx;
        // "no-band" - no band of this nozzle covers the step. "too-thin" - a band covers it, but everything
        // under the step is occupied and the clear span left is thinner than this nozzle can extrude.
        const char              *source;
        // What was lost. Recovery takes back only the column over it, so the rest of the slab that takes it
        // keeps its own span.
        ExPolygons               area;
        // A too-thin bottom face resting on nothing. It is dropped rather than absorbed: the slab above keeps
        // its own floor, and the step above the face is typed as the bridge over it instead.
        bool                     floating { false };
        // A too-thin local top nothing stands on: the fringe of a shrinking shape, laid bare as top surface.
        // It is dropped like any fringe; absorbing it would print each one as an island with its own walls.
        bool                     exposed { false };
    };
    std::vector<PendingOrphan> pending_orphans;
    for (size_t region_id = 0; region_id < region_count; ++ region_id) {
        const double nozzle = region_nozzles[region_id];
        if (nozzle <= EPSILON)
            continue;
        const AdaptiveLayerHeightRange range = adaptive_layer_height_range(nozzle);
        const size_t band_size = adaptive_layer_band_size(nozzle, min_nozzle, m_slicing_params.layer_height);

        std::vector<unsigned char> has_material(layer_count, 0);
        for (size_t layer_idx = 0; layer_idx < layer_count; ++ layer_idx)
            has_material[layer_idx] = ! m_layers[layer_idx]->get_region(region_id)->raw_slices.empty();

        if (band_size < 2) {
            // This nozzle extrudes the slicing grid itself, so it prints every layer exactly as sliced.
            for (size_t layer_idx = 0; layer_idx < layer_count; ++ layer_idx)
                if (has_material[layer_idx])
                    events.push_back({ region_id, nozzle, range,
                                       { layer_idx, layer_idx, layer_heights[layer_idx] },
                                       layer_idx, false });
            BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] region=" << region_id << " nozzle=" << nozzle
                                     << " band_size=1 -> prints every layer";
            continue;
        }

        // One diameter owns one ladder. Region/colour start layers do not create a new phase.
        const std::vector<AdaptiveLayerBand> bands =
            build_adaptive_layer_bands(layer_heights, band_size, range, band_tops);

        std::vector<AdaptiveLayerBand> live_bands;
        std::vector<unsigned char>     covered(layer_count, 0);
        for (const AdaptiveLayerBand &band : bands) {
            AdaptiveLayerBand live = band;
            // The first band is a snapshot of the object base and keeps its grid top whatever it holds.
            if (band.bottom_idx != 0 &&
                ! pull_adaptive_band_top_to_material(live, layer_heights, range, has_material))
                continue;
            for (size_t layer_idx = live.bottom_idx; layer_idx <= live.top_idx; ++ layer_idx)
                covered[layer_idx] = 1;
            live_bands.emplace_back(live);
        }

        // Layers this region owns that no band covers: a colour tail ending inside a band, or a step the
        // ladder had to bridge with a single-layer group. A run the nozzle can extrude gets bands of its own.
        // Printing a thinner one as sliced is what put a 0.1 mm extrusion under a 0.6 nozzle, so it is folded
        // into a neighbouring band while that band's height stays printable, and otherwise recorded as an
        // orphan for the resolution pass below.
        std::string orphans;
        for (size_t layer_idx = 0; layer_idx < layer_count; ) {
            if (covered[layer_idx] || ! has_material[layer_idx]) {
                ++ layer_idx;
                continue;
            }
            size_t run_top = layer_idx;
            while (run_top + 1 < layer_count && ! covered[run_top + 1] && has_material[run_top + 1])
                ++ run_top;
            orphans += "[" + std::to_string(layer_idx) + "," + std::to_string(run_top) + "]";

            // A run this nozzle can extrude on its own is not thin, it is just off the ladder: 0.1 under a 0.4
            // nozzle. It is cut into printable bands of its own, which then go through arbitration like every
            // other band. Only a run thinner than one extrusion is left to the repairs below.
            std::vector<std::pair<size_t, size_t>> own_bands;
            if (split_adaptive_layer_span(layer_heights, layer_idx, run_top, band_size, range, own_bands)) {
                for (const std::pair<size_t, size_t> &own : own_bands)
                    live_bands.push_back({ own.first, own.second, span_height(own.first, own.second) });
                for (size_t idx = layer_idx; idx <= run_top; ++ idx)
                    covered[idx] = 1;
                layer_idx = run_top + 1;
                continue;
            }

            AdaptiveLayerBand *below = nullptr;
            AdaptiveLayerBand *above = nullptr;
            for (AdaptiveLayerBand &band : live_bands) {
                if (layer_idx > 0 && band.top_idx == layer_idx - 1)
                    below = &band;
                if (band.bottom_idx == run_top + 1)
                    above = &band;
            }
            // Growing the band above pulls its floor down; growing the one below lifts this colour's top face
            // by the run. Either keeps the material, so prefer them over giving the run away. The band above
            // goes first: it keeps its group top, so no new print Z appears off the ladder.
            auto absorb = [&](double ceiling) {
                if (above != nullptr) {
                    const double height = span_height(layer_idx, above->top_idx);
                    if (height >= range.min_height - EPSILON && height <= ceiling + EPSILON) {
                        above->bottom_idx    = layer_idx;
                        above->merged_height = height;
                        return true;
                    }
                }
                if (below != nullptr) {
                    const double height = span_height(below->bottom_idx, run_top);
                    if (height >= range.min_height - EPSILON && height <= ceiling + EPSILON) {
                        below->top_idx       = run_top;
                        below->merged_height = height;
                        return true;
                    }
                }
                return false;
            };
            // Re-cut the band below and the run into two slabs inside the window, keeping both outer faces.
            auto split = [&]() {
                size_t split_top_idx;
                if (below == nullptr ||
                    ! split_before_tail(below->bottom_idx, below->top_idx, run_top, range, split_top_idx))
                    return false;
                below->top_idx       = split_top_idx;
                below->merged_height = span_height(below->bottom_idx, split_top_idx);
                // Invalidates below and above, so nothing may follow a successful split.
                live_bands.push_back({ split_top_idx + 1, run_top, span_height(split_top_idx + 1, run_top) });
                return true;
            };
            // Heights inside the preferred window come first, and a whole slab before a cut one: both neighbours
            // are offered the preferred ceiling, then the run may be re-cut with the band below, and only then
            // may a neighbour grow to the relaxed ceiling. Same order as the orphan resolution below.
            if (absorb(range.max_height) || split() || absorb(nozzle))
                for (size_t idx = layer_idx; idx <= run_top; ++ idx)
                    covered[idx] = 1;
            else {
                Polygons run_area;
                for (size_t idx = layer_idx; idx <= run_top; ++ idx)
                    polygons_append(run_area, to_polygons(m_layers[idx]->get_region(region_id)->raw_slices));
                pending_orphans.push_back({ region_id, range, nozzle, layer_idx, run_top, "no-band",
                                            union_ex(run_area) });
            }
            layer_idx = run_top + 1;
        }

        std::string span;
        for (const AdaptiveLayerBand &band : live_bands) {
            span += "[" + std::to_string(band.bottom_idx) + "," + std::to_string(band.top_idx) + "]";
            events.push_back({ region_id, nozzle, range, band, band.bottom_idx, true });
        }

        BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] region=" << region_id << " nozzle=" << nozzle
                                 << " band_size=" << band_size
                                 << " range=[" << range.min_height << "," << range.max_height << "]"
                                 << " bands=" << live_bands.size() << " " << span
                                 << " orphans=" << (orphans.empty() ? "none" : orphans);
    }
    // Bottom to top for merged slabs. Outside the layer-0 reservation of a first band, fixed-grid events are
    // registered as immutable occupancy before this arbitration, so a coarse band cannot claim a layer that
    // a fine nozzle will extrude later. Where two merged ladders start together the coarser one still wins.
    std::stable_sort(events.begin(), events.end(), [](const MergeEvent &lhs, const MergeEvent &rhs) {
        if (lhs.band.bottom_idx != rhs.band.bottom_idx)
            return lhs.band.bottom_idx < rhs.band.bottom_idx;
        if (std::abs(lhs.nozzle - rhs.nozzle) > EPSILON)
            return lhs.nozzle > rhs.nozzle;
        if (lhs.band.top_idx != rhs.band.top_idx)
            return lhs.band.top_idx < rhs.band.top_idx;
        return lhs.region_id < rhs.region_id;
    });

    // Physical occupancy on the fine slicing grid. A merged patch occupies every step of its Z span even
    // though its G-code is emitted only on the group-top layer.
    std::vector<ExPolygons> occupied(layer_count);
    auto occupy = [&occupied](size_t layer_idx, const ExPolygons &area) {
        if (area.empty())
            return;
        Polygons combined = to_polygons(occupied[layer_idx]);
        polygons_append(combined, to_polygons(area));
        occupied[layer_idx] = union_ex(combined);
    };
    struct FirstBandClaim {
        size_t     region_id;
        size_t     top_idx;
        ExPolygons area;
    };
    std::vector<FirstBandClaim> first_band_claims;
    // Resolved slabs, kept in planning order until the orphan resolution below can no longer change them.
    struct PlannedPatch {
        size_t             region_id;
        // The band's planned floor. Marker copies start here even when the patch itself was clipped higher.
        size_t             store_bottom_idx;
        AdaptiveMergePatch patch;
    };
    std::vector<PlannedPatch> planned;

    // The first coarse band is anchored to its true layer-0 contour, which owns that footprint throughout
    // the band. Reserve it before registering fixed-grid regions; later coarse bands still yield to those
    // immutable fine-nozzle extrusions.
    std::vector<ExPolygons> first_band_reservations(layer_count);
    for (const MergeEvent &event : events) {
        if (! event.merged || event.band.bottom_idx != 0)
            continue;
        const ExPolygons &anchor = m_layers.front()->get_region(event.region_id)->raw_slices;
        if (anchor.empty())
            continue;
        for (size_t layer_idx = 0; layer_idx <= event.band.top_idx; ++ layer_idx) {
            Polygons combined = to_polygons(first_band_reservations[layer_idx]);
            polygons_append(combined, to_polygons(anchor));
            first_band_reservations[layer_idx] = union_ex(combined);
        }
    }

    // Fixed-grid regions are emitted exactly as sliced and have no later clipping pass. Register their
    // unreserved footprint first, including events whose layer lies inside a non-first merged band's span.
    for (const MergeEvent &event : events) {
        if (event.merged)
            continue;
        ExPolygons area = m_layers[event.band.top_idx]->get_region(event.region_id)->raw_slices;
        if (! first_band_reservations[event.band.top_idx].empty())
            area = diff_ex(area, first_band_reservations[event.band.top_idx]);
        occupy(event.band.top_idx, area);
    }

    for (const MergeEvent &event : events) {
        m_print->throw_if_canceled();
        const size_t region_id = event.region_id;
        if (! event.merged)
            continue;

        const AdaptiveLayerBand &band       = event.band;
        const bool               first_band = band.bottom_idx == 0;
        // Planning already resolved the top against the material this region owns.
        const AdaptiveLayerBand &live = band;
        if (first_band && m_layers.front()->get_region(region_id)->raw_slices.empty()) {
            AdaptiveMergePatch patch;
            patch.bottom_idx    = live.bottom_idx;
            patch.top_idx       = live.top_idx;
            patch.merged_height = live.merged_height;
            patch.set_area({});
            for (size_t layer_idx = live.bottom_idx; layer_idx <= live.top_idx; ++ layer_idx) {
                AdaptiveMergePatch stored = patch;
                stored.group_top = layer_idx == live.top_idx;
                m_layers[layer_idx]->get_region(region_id)->adaptive_merge_patches.emplace_back(std::move(stored));
            }
            continue;
        }
        // The first band is a snapshot of the true first layer. Later bands use their top contour.
        const size_t anchor_idx  = first_band ? 0 : live.top_idx;
        const ExPolygons  anchor = m_layers[anchor_idx]->get_region(region_id)->raw_slices;
        const double top_area    = ::Slic3r::area(anchor) * SCALING_FACTOR * SCALING_FACTOR;

        // A band shows one contour over its whole Z span, so a volume whose top face falls inside the band
        // is not in that contour at all: on the steps it does occupy it would be neither walled nor filled.
        // Give what ends inside the band its own group top, on the highest step where it still exists.
        //
        // The fringe by which a shrinking shape - a cone, a dome - exceeds the contour above it is not such a
        // volume: it cannot hold a bead, and the ladder has always accepted it as inherent underfill. Only
        // what this nozzle could really lay a bead into is worth a ceiling of its own.
        //
        // The first band is excluded. Its anchor is the object base by design, and pulling side-wall
        // material up into it is exactly what that choice exists to prevent.
        struct Slab {
            size_t     top_idx;
            ExPolygons area;
        };
        std::vector<Slab> slabs { { live.top_idx, anchor } };
        if (! first_band) {
            Polygons inside;
            for (size_t layer_idx = live.bottom_idx; layer_idx < live.top_idx; ++ layer_idx)
                polygons_append(inside, to_polygons(m_layers[layer_idx]->get_region(region_id)->raw_slices));
            ExPolygons ends_inside =
                adaptive_printable_core(diff_ex(union_ex(inside), anchor), event.nozzle);
            // Top down, so each piece is claimed by the highest step it still exists on.
            for (size_t layer_idx = live.top_idx; layer_idx-- > live.bottom_idx && ! ends_inside.empty();) {
                ExPolygons here = adaptive_printable_core(
                    intersection_ex(ends_inside, m_layers[layer_idx]->get_region(region_id)->raw_slices),
                    event.nozzle);
                if (here.empty())
                    continue;
                ends_inside = diff_ex(ends_inside, here);
                slabs.push_back({ layer_idx, std::move(here) });
            }
        }

        std::vector<AdaptiveMergePatch> patches;
        // Too-thin orphans recorded for this band, kept to decide whether the empty marker is still needed.
        struct BandOrphan {
            size_t     bottom_idx;
            size_t     top_idx;
            ExPolygons area;
        };
        std::vector<BandOrphan> band_orphans;
        for (const Slab &slab : slabs) {
            ExPolygons area = occupied[slab.top_idx].empty() ?
                slab.area : diff_ex(slab.area, occupied[slab.top_idx]);

            // Partition the XY footprint by the highest occupied step underneath it. Every piece keeps this
            // slab's group top, but starts immediately above its own local obstruction. This avoids both
            // overlap and the gap that would result from raising the complete patch for a partial conflict.
            ExPolygons assigned;
            // The first step whose clear span is too thin to extrude. From there up this slab can place
            // nothing, so whatever footprint is still unassigned has lost its owner.
            size_t     thin_bottom_idx = slab.top_idx + 1;
            // A merged extrusion is laid onto whatever is below its floor, so it cannot reach down into a step
            // that holds no object material under its footprint: a colour starting on a bridge in the middle
            // of a band would otherwise hang below the real bottom face. The first band rests on the bed.
            // Fringes too narrow to hold a bead of this nozzle are the usual underfill of a sloped wall.
            //
            // Only a face too thin for this nozzle is held off, and then dropped as an orphan. A face that could be
            // extruded on its own is not cut out of the slab: a patch of its own would wall it off from the
            // material it rests against, so it hangs from the band floor with the rest of the contour.
            std::vector<ExPolygons> unsupported(slab.top_idx + 1);
            if (! first_band && ! area.empty()) {
                Polygons thin_faces;
                for (size_t layer_idx = live.bottom_idx; layer_idx < slab.top_idx; ++ layer_idx) {
                    unsupported[layer_idx] = adaptive_printable_pieces(
                        diff_ex(area, m_layers[layer_idx]->lslices), event.nozzle);
                    // Missing on this step, so it starts on the step above at the earliest.
                    if (span_height(layer_idx + 1, slab.top_idx) < event.range.min_height - EPSILON)
                        polygons_append(thin_faces, to_polygons(unsupported[layer_idx]));
                }
                const ExPolygons thin_area = union_ex(thin_faces);
                for (size_t layer_idx = live.bottom_idx; layer_idx < slab.top_idx; ++ layer_idx)
                    unsupported[layer_idx] = thin_area.empty() ? ExPolygons{} : adaptive_printable_pieces(
                        intersection_ex(unsupported[layer_idx], thin_area), event.nozzle);
            }
            for (size_t bottom_idx = live.bottom_idx; bottom_idx <= slab.top_idx && ! area.empty(); ++ bottom_idx) {
                const double height = span_height(bottom_idx, slab.top_idx);
                // A band that absorbed an orphan may exceed the preferred 0.7D ceiling. Keep the same 1.0D
                // ceiling used when it was accepted; otherwise it is turned into an empty patch here.
                if (height > event.nozzle + EPSILON)
                    continue;
                if (height < event.range.min_height - EPSILON) {
                    thin_bottom_idx = bottom_idx;
                    break;
                }

                Polygons blockers;
                for (size_t layer_idx = bottom_idx; layer_idx < slab.top_idx; ++ layer_idx) {
                    polygons_append(blockers, to_polygons(occupied[layer_idx]));
                    polygons_append(blockers, to_polygons(unsupported[layer_idx]));
                }
                ExPolygons clear = blockers.empty() ? area : diff_ex(area, union_ex(blockers));
                if (! assigned.empty())
                    clear = diff_ex(clear, assigned);
                if (clear.empty())
                    continue;

                AdaptiveMergePatch patch;
                patch.bottom_idx    = bottom_idx;
                patch.top_idx       = slab.top_idx;
                patch.merged_height = height;
                patch.set_area(std::move(clear));
                Polygons combined = to_polygons(assigned);
                polygons_append(combined, to_polygons(patch.area()));
                assigned = union_ex(combined);
                patches.emplace_back(std::move(patch));
            }

            // Steps the partition had to give up on are the second way a step loses its owner: a slab does
            // cover them, but everything underneath is occupied and the clear span left is below this
            // nozzle's minimum. Recorded for the same reason as a step no band could take - the alternative
            // is rediscovering it later from the raw slices, where it cannot be told from a fringe.
            const ExPolygons unassigned = diff_ex(area, assigned);
            if (thin_bottom_idx <= slab.top_idx && ! unassigned.empty()) {
                // A local top slab ends inside the band. Where nothing stands on it, its too-thin part is the
                // fringe by which a shrinking shape - a dome, the top of a head - exceeds the contour above, laid
                // bare as top surface. Leaving it out costs one base step on that surface, the underfill every
                // sloped wall has. Lifting the slab below over it would print each such fringe as an island of
                // its own, walled and seamed, on every band up the slope. Only what something stands on has to
                // be taken back, or it leaves a hole under that material.
                ExPolygons covered = unassigned;
                ExPolygons exposed;
                if (slab.top_idx != live.top_idx) {
                    const ExPolygons &above = m_layers[slab.top_idx + 1]->lslices;
                    exposed = diff_ex(unassigned, above);
                    covered = intersection_ex(unassigned, above);
                }
                if (! covered.empty()) {
                    const bool floating = thin_bottom_idx > 0 && ! adaptive_printable_pieces(
                        diff_ex(covered, m_layers[thin_bottom_idx - 1]->lslices), event.nozzle).empty();
                    pending_orphans.push_back({ region_id, event.range, event.nozzle,
                                                thin_bottom_idx, slab.top_idx, "too-thin", std::move(covered), floating });
                }
                if (! exposed.empty())
                    pending_orphans.push_back({ region_id, event.range, event.nozzle,
                                                thin_bottom_idx, slab.top_idx, "too-thin", std::move(exposed), false, true });
                band_orphans.push_back({ thin_bottom_idx, slab.top_idx, unassigned });
            }

            BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] region=" << region_id
                                     << " band=[" << band.bottom_idx << "," << band.top_idx << "]"
                                     << " slab=[" << live.bottom_idx << "," << slab.top_idx << "]"
                                     << (slab.top_idx == live.top_idx ? " anchor" : " local_top")
                                     << " raw_area="
                                     << ::Slic3r::area(slab.area) * SCALING_FACTOR * SCALING_FACTOR
                                     << " after_occupied="
                                     << ::Slic3r::area(area) * SCALING_FACTOR * SCALING_FACTOR
                                     << " unassigned="
                                     << ::Slic3r::area(unassigned) * SCALING_FACTOR * SCALING_FACTOR
                                     << " thin_from=" << (thin_bottom_idx > slab.top_idx ?
                                                          std::string("none") : std::to_string(thin_bottom_idx))
                                     << (area.empty() ? " DROPPED" : " KEPT");
        }

        // The empty marker suppresses the whole region over the band. It can be left out only when every piece
        // of material the region holds inside the band belongs to one of its too-thin orphans: orphan resolution
        // then absorbs or suppresses all of it, while the marker would void the orphan's own fill (a bridge,
        // say) before the slab absorbing it could lift it. Anything else - material under another nozzle's
        // occupancy, a fringe no slab took - would otherwise fall back to the base layer height.
        bool orphans_own_band = ! band_orphans.empty();
        for (size_t layer_idx = live.bottom_idx; layer_idx <= live.top_idx && orphans_own_band; ++ layer_idx) {
            const ExPolygons &raw = m_layers[layer_idx]->get_region(region_id)->raw_slices;
            if (raw.empty())
                continue;
            Polygons owned;
            for (const BandOrphan &orphan : band_orphans)
                if (orphan.bottom_idx <= layer_idx && layer_idx <= orphan.top_idx)
                    polygons_append(owned, to_polygons(orphan.area));
            // Only numerical slivers between the two polygonisations may be left over.
            orphans_own_band = ! owned.empty() &&
                opening_ex(diff_ex(raw, union_ex(owned)), float(scale_(0.01))).empty();
        }
        if (patches.empty() && ! orphans_own_band) {
            AdaptiveMergePatch patch;
            patch.bottom_idx    = live.bottom_idx;
            patch.top_idx       = live.top_idx;
            patch.merged_height = live.merged_height;
            patch.set_area({});
            patches.emplace_back(std::move(patch));
        }

        BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] region=" << region_id
                                 << " band=[" << band.bottom_idx << "," << band.top_idx << "]"
                                 << " live=[" << live.bottom_idx << "," << live.top_idx << "]"
                                 << " top_raw_area=" << top_area
                                 << " slabs=" << slabs.size()
                                 << " patches=" << patches.size();

        for (AdaptiveMergePatch &patch : patches) {
            for (size_t layer_idx = patch.bottom_idx; layer_idx <= patch.top_idx; ++ layer_idx)
                occupy(layer_idx, patch.area());

            // Held back until orphan resolution below has had its say: it may still drop a slab's floor,
            // and the marker layers under a locally clipped patch have to grow with it.
            planned.push_back({ region_id, event.source_bottom_idx, std::move(patch) });
        }
    }

    // Resolve the runs recorded while planning, in the same order as a run is resolved during planning:
    // heights inside the preferred window come first, a whole slab before a cut one, and the relaxed 1.0D
    // ceiling is the last resort before giving the run away.
    //   1. the slab above lowers its floor over the run, within 0.7D;
    //   2. the slab below lifts its top over the run, within 0.7D;
    //   3. the run is re-cut with the slab below into two slabs inside the window;
    //   4. as 1. and 2., up to the relaxed ceiling.
    // A floating face skips all of them: the slab above keeps its floor and bridges over it. So does an exposed
    // fringe: nothing stands on it, so leaving it out is the underfill every sloped wall has.
    //
    // A run nobody can absorb keeps its empty group top. That marker is the established "nothing is
    // extruded here": it clears the perimeters and makes combine_adaptive_infill() void the fill, so the
    // step cannot fall back to a base-grid extrusion this nozzle is unable to lay down.
    enum class Recovery { FromAbove, FromBelow, Split };
    for (const PendingOrphan &orphan : pending_orphans) {
        m_print->throw_if_canceled();
        ExPolygons remaining = orphan.area;

        // Take the run back column by column into a slab of its region touching it. Only the column over the
        // lost footprint changes; the rest of that slab keeps its own span.
        //   FromAbove - the slab above lowers the column's floor to the run's bottom, keeping its group top.
        //   FromBelow - the slab below lifts the column's top to the run's top, keeping its floor.
        //   Split     - the column is re-cut with the slab below into two slabs inside the window, keeping
        //               the slab's floor and the run's top.
        // A slab resting on the bed belongs to the first band, whose height is fixed; it is never lifted or cut.
        auto recover = [&](Recovery mode, double ceiling) {
            const size_t planned_count = planned.size();
            for (size_t planned_idx = 0; planned_idx < planned_count && ! remaining.empty(); ++ planned_idx) {
                PlannedPatch &donor = planned[planned_idx];
                if (donor.region_id != orphan.region_id || donor.patch.area().empty())
                    continue;
                if (mode == Recovery::FromAbove ? donor.patch.bottom_idx != orphan.top_idx + 1 :
                        donor.patch.bottom_idx == 0 || donor.patch.top_idx + 1 != orphan.bottom_idx)
                    continue;
                size_t split_top_idx = 0;
                if (mode == Recovery::Split) {
                    if (! split_before_tail(donor.patch.bottom_idx, donor.patch.top_idx, orphan.top_idx,
                                            orphan.range, split_top_idx))
                        continue;
                } else if (mode == Recovery::FromAbove ?
                               span_height(orphan.bottom_idx, donor.patch.top_idx) > ceiling + EPSILON :
                               span_height(donor.patch.bottom_idx, orphan.top_idx) > ceiling + EPSILON)
                    continue;

                m_print->throw_if_canceled();
                ExPolygons recovered = intersection_ex(donor.patch.area(), remaining);
                // The column has to exist on every step from where a new group top starts: the run's bottom, or
                // the split when cut, where the lower slab now ends and shows its contour. Below that the donor
                // already holds it. Only the run is checked against other occupancy: the donor owns its own steps.
                // A nozzle cannot dip below an extrusion standing on the run, so a conflict only removes its own
                // part of the column.
                const size_t check_from = mode == Recovery::Split ? split_top_idx : orphan.bottom_idx;
                for (size_t idx = check_from; idx <= orphan.top_idx && ! recovered.empty(); ++ idx) {
                    recovered = intersection_ex(recovered, m_layers[idx]->get_region(orphan.region_id)->raw_slices);
                    if (idx >= orphan.bottom_idx && ! occupied[idx].empty())
                        recovered = diff_ex(recovered, occupied[idx]);
                }
                recovered = adaptive_printable_pieces(std::move(recovered), region_nozzles[orphan.region_id]);
                if (recovered.empty())
                    continue;

                std::vector<PlannedPatch> pieces;
                if (mode == Recovery::Split) {
                    PlannedPatch lower = donor;
                    lower.patch.top_idx       = split_top_idx;
                    lower.patch.merged_height = span_height(lower.patch.bottom_idx, split_top_idx);
                    lower.patch.set_area(recovered);
                    pieces.emplace_back(std::move(lower));
                }
                PlannedPatch column = donor;
                if (mode == Recovery::FromAbove)
                    column.patch.bottom_idx = orphan.bottom_idx;
                else {
                    if (mode == Recovery::Split) {
                        column.store_bottom_idx = split_top_idx + 1;
                        column.patch.bottom_idx = split_top_idx + 1;
                    }
                    column.patch.top_idx = orphan.top_idx;
                }
                column.patch.merged_height = span_height(column.patch.bottom_idx, column.patch.top_idx);
                column.patch.set_area(recovered);
                pieces.emplace_back(std::move(column));

                ExPolygons unchanged = diff_ex(donor.patch.area(), recovered);
                remaining = diff_ex(remaining, recovered);
                // Occupancy outside the run is unchanged; only the run is filled in.
                for (size_t idx = orphan.bottom_idx; idx <= orphan.top_idx; ++ idx)
                    occupy(idx, recovered);
                const AdaptiveMergePatch &taken = pieces.back().patch;
                if (mode == Recovery::Split)
                    BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] orphan region=" << orphan.region_id
                                             << " [" << orphan.bottom_idx << "," << orphan.top_idx << "]"
                                             << " " << orphan.source << " rebalanced from below, split=" << split_top_idx
                                             << " h=" << pieces.front().patch.merged_height << "+" << taken.merged_height;
                else
                    BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] orphan region=" << orphan.region_id
                                             << " [" << orphan.bottom_idx << "," << orphan.top_idx << "]"
                                             << " " << orphan.source
                                             << (mode == Recovery::FromAbove ? " absorbed from above into [" :
                                                                               " lifted from below into [")
                                             << taken.bottom_idx << "," << taken.top_idx << "] h=" << taken.merged_height
                                             << (taken.merged_height > orphan.range.max_height + EPSILON ?
                                                 " RELAXED_MAX" : "");
                // The donor itself is reused for the first piece, or keeps what the column left of it.
                // Do not use donor after appending: growing planned may invalidate the reference.
                size_t first_new = 0;
                if (unchanged.empty())
                    donor = std::move(pieces[first_new ++]);
                else
                    donor.patch.set_area(std::move(unchanged));
                for (size_t idx = first_new; idx < pieces.size(); ++ idx)
                    planned.emplace_back(std::move(pieces[idx]));
            }
            return remaining.empty();
        };

        if (! orphan.floating && ! orphan.exposed &&
            (recover(Recovery::FromAbove, orphan.range.max_height) ||
             recover(Recovery::FromBelow, orphan.range.max_height) ||
             recover(Recovery::Split, orphan.range.max_height) ||
             recover(Recovery::FromAbove, orphan.max_height) ||
             recover(Recovery::FromBelow, orphan.max_height)))
            continue;

        for (size_t idx = orphan.bottom_idx; idx <= orphan.top_idx; ++ idx) {
            AdaptiveMergePatch patch;
            patch.bottom_idx    = idx;
            patch.top_idx       = idx;
            patch.group_top     = true;
            patch.merged_height = layer_heights[idx];
            patch.set_area({});
            patch.set_suppressed_area(intersection_ex(
                remaining, m_layers[idx]->get_region(orphan.region_id)->raw_slices));
            m_layers[idx]->get_region(orphan.region_id)->adaptive_merge_patches.emplace_back(std::move(patch));
        }
        BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] orphan region=" << orphan.region_id
                                 << " [" << orphan.bottom_idx << "," << orphan.top_idx << "]"
                                 << " " << orphan.source << (orphan.floating ? " floating" : "")
                                 << (orphan.exposed ? " exposed" : "") << " suppressed";
    }

    for (const PlannedPatch &planned_patch : planned) {
        // Orphan recovery may lower a patch after the initial partition. Build claims from the final span,
        // but only for patches whose source band and resolved floor are both truly anchored at layer 0.
        if (planned_patch.store_bottom_idx == 0 && planned_patch.patch.bottom_idx == 0 &&
            ! planned_patch.patch.area().empty())
            first_band_claims.push_back(
                { planned_patch.region_id, planned_patch.patch.top_idx, planned_patch.patch.area() });

        // Marker copies reach down to the band's planned floor as well as to the absorbed one: every step
        // the slab stands on is swallowed and must not fall back to a thin-layer toolpath.
        const size_t store_bottom = std::min(planned_patch.store_bottom_idx, planned_patch.patch.bottom_idx);
        for (size_t layer_idx = store_bottom; layer_idx <= planned_patch.patch.top_idx; ++ layer_idx) {
            AdaptiveMergePatch stored = planned_patch.patch;
            stored.group_top = layer_idx == planned_patch.patch.top_idx;
            m_layers[layer_idx]->get_region(planned_patch.region_id)
                ->adaptive_merge_patches.emplace_back(std::move(stored));
        }
    }

    // The layer-0 snapshot owns its XY footprint through its group top against fixed-grid regions. Merged
    // regions were already partitioned through patch.area(); trimming their source slices here would corrupt
    // the layer-0 contour from which their own first-band walls are generated.
    for (const FirstBandClaim &claim : first_band_claims)
        for (size_t layer_idx = 0; layer_idx <= claim.top_idx; ++ layer_idx)
            for (size_t region_id = 0; region_id < region_count; ++ region_id) {
                if (region_id == claim.region_id)
                    continue;
                LayerRegion *region = m_layers[layer_idx]->get_region(region_id);
                if (! region->adaptive_merge_patches.empty())
                    continue;
                Surfaces kept;
                for (const Surface &surface : region->slices.surfaces)
                    for (ExPolygon &expolygon : diff_ex(ExPolygons{ surface.expolygon }, claim.area))
                        kept.emplace_back(surface, std::move(expolygon));
                region->slices.set(std::move(kept));
            }
}

// Real overhangs of a merged span are already typed on the physical layers by detect_surfaces_type()
// and bridge_over_infill(). Only those surfaces are lifted to the group top, so nothing here can invent a
// bridge the unmerged slice did not have.
//
// Every layer of the span is voided by combine_adaptive_infill(), so the merged extrusion rests on the
// layer below the span, not on anything the span used to hold. Sparse fill inside the span is therefore no
// reason to drop a bridge - it is the very thing that gets taken away, which is why a shell that starts
// mid-band needs its internal bridge more than the unmerged slice did, not less.
static Surfaces collect_span_bridges(const LayerPtrs  &layers,
                                     size_t            region_id,
                                     size_t            bottom_idx,
                                     size_t            top_idx,
                                     const ExPolygons &merge_area)
{
    Surfaces out;
    Polygons claimed;

    auto claim = [&out, &claimed](const Surface &templ, ExPolygons &&area) {
        if (! claimed.empty())
            area = diff_ex(area, union_ex(claimed));
        for (ExPolygon &expolygon : area) {
            out.emplace_back(templ, std::move(expolygon));
            polygons_append(claimed, to_polygons(out.back().expolygon));
        }
    };

    for (size_t layer_idx = bottom_idx; layer_idx <= top_idx; ++ layer_idx)
        for (const Surface &surface : layers[layer_idx]->get_region(region_id)->fill_surfaces.surfaces)
            if (surface.is_bridge())
                claim(surface, intersection_ex(ExPolygons{ surface.expolygon }, merge_area));
    return out;
}

// Move the fill of a merge span onto its group-top layer. Fill using the wall nozzle follows the wall
// patches; fill using another nozzle diameter is planned independently with its own height window.
void PrintObject::combine_adaptive_infill()
{
    const PrintConfig &print_config = this->print()->config();

    if (! this->print()->uses_multiple_nozzle_diameters())
        return;

    const size_t region_count = this->num_printing_regions();
    const size_t layer_count = m_layers.size();

    std::vector<double> layer_heights;
    layer_heights.reserve(layer_count);
    for (const Layer *layer : m_layers)
        layer_heights.emplace_back(layer->height);

    // Measured against the same reference compute_adaptive_merge_groups() uses, so a fill band and a wall
    // band of one diameter always cover the same steps.
    const double min_nozzle = band_reference_nozzle(*this);
    if (min_nozzle <= EPSILON)
        return;

    // Fill follows the same fixed nozzle ladder as walls. Colour transitions do not split either grid.
    const std::vector<uint8_t> band_tops;

    // The merged extrusion of the group-top layer already fills this volume, so the fill of the layers below
    // must disappear. Surfaces are rebuilt one by one to keep the template (bridge angle, thickness) of the
    // parts that stay outside the area.
    auto void_fill = [this](LayerRegion *layerm, const ExPolygons &area) {
        if (area.empty())
            return;
        const BoundingBox area_bbox = get_extents(area);
        Surfaces   kept;
        ExPolygons voided;
        kept.reserve(layerm->fill_surfaces.surfaces.size());
        for (const Surface &surface : layerm->fill_surfaces.surfaces) {
            m_print->throw_if_canceled();
            // Splitting a void surface again leaves it void; it only multiplies the surfaces every later
            // call has to clip.
            const BoundingBox surface_bbox = get_extents(surface.expolygon);
            if (surface.surface_type == stInternalVoid || ! surface_bbox.overlap(area_bbox)) {
                kept.emplace_back(surface);
                continue;
            }
            // The area may cover a whole layer while a surface is small; clipping it to the surface's
            // bounding box first keeps the result and avoids feeding every point of it to each operation.
            const Polygons clip = ClipperUtils::clip_clipper_polygons_with_subject_bbox(
                area, surface_bbox.inflated(SCALED_EPSILON));
            if (clip.empty()) {
                kept.emplace_back(surface);
                continue;
            }
            for (ExPolygon &expolygon : diff_ex(ExPolygons{ surface.expolygon }, clip))
                kept.emplace_back(surface, std::move(expolygon));
            expolygons_append(voided, intersection_ex(ExPolygons{ surface.expolygon }, clip));
        }
        if (voided.empty())
            return;
        layerm->fill_surfaces.set(std::move(kept));
        layerm->fill_surfaces.append(union_ex(to_polygons(voided)), stInternalVoid);
    };
    // A layer whose whole region is swallowed extrudes nothing of it, so every fill surface turns void at
    // once. Fill and G-code export skip only stInternalVoid, and a merged-out layer must have no extrusions.
    auto void_whole_fill = [](LayerRegion *layerm) {
        if (layerm->fill_surfaces.empty())
            return;
        layerm->fill_surfaces.set(union_ex(to_polygons(layerm->fill_surfaces.surfaces)), stInternalVoid);
    };

    // The merged extrusion covers the whole Z span, so a solid requirement of any layer inside the span has
    // to be honored on the group top. Only the footprint that asks for solid is promoted: promoting the
    // complete merge area would turn every sparse column of the span into solid fill.
    auto span_solid_area = [](const Polygons &solid, const ExPolygons &merge_area) {
        return solid.empty() ? ExPolygons{} : intersection_ex(merge_area, union_ex(solid));
    };

    // Surface types were detected on the fine slicing grid, but a merged extrusion is exposed according
    // to the footprint of the next physical slab. A patch stored on a swallowed layer still describes
    // that slab because all copies across its span share the group-top geometry.
    const bool spiral_mode      = print_config.spiral_mode.value;
    const bool interface_shells = ! spiral_mode && m_config.interface_shells.value;
    std::unordered_map<size_t, ExPolygons> extrusion_footprint_cache;
    auto extrusion_footprint = [this, interface_shells, region_count, &extrusion_footprint_cache](
                                  size_t layer_idx, size_t region_id) -> const ExPolygons& {
        static const ExPolygons empty;
        if (layer_idx >= m_layers.size())
            return empty;

        const size_t cache_region = interface_shells ? region_id : 0;
        const size_t cache_key    = layer_idx * (interface_shells ? region_count : 1) + cache_region;
        if (auto cached = extrusion_footprint_cache.find(cache_key); cached != extrusion_footprint_cache.end())
            return cached->second;

        m_print->throw_if_canceled();
        Polygons footprint;
        const size_t first_region = interface_shells ? region_id : 0;
        const size_t last_region  = interface_shells ? region_id + 1 : region_count;
        for (size_t current_region = first_region; current_region < last_region; ++ current_region) {
            const LayerRegion *layerm = m_layers[layer_idx]->get_region(current_region);
            if (layerm->adaptive_merge_patches.empty()) {
                polygons_append(footprint, to_polygons(layerm->slices.surfaces));
            } else {
                for (const AdaptiveMergePatch &patch : layerm->adaptive_merge_patches)
                    polygons_append(footprint, to_polygons(patch.area()));
            }
        }
        return extrusion_footprint_cache.emplace(cache_key, union_ex(footprint)).first->second;
    };

    // deferred_void: when set, the swallowed-layer voids are collected there per layer instead of applied now.
    auto apply_merged_fill = [&void_fill, &span_solid_area, &extrusion_footprint, spiral_mode, this](
                                 size_t region_id, size_t bottom_idx, size_t top_idx, double merged_height,
                                 const ExPolygons &merge_area,
                                 bool includes_sparse, bool includes_solid, bool void_lower_layers,
                                 std::vector<Polygons> *deferred_void) {
        Polygons solid;
        if (includes_solid)
            for (size_t layer_idx = bottom_idx; layer_idx <= top_idx; ++layer_idx)
                for (const Surface &surface : m_layers[layer_idx]->get_region(region_id)->fill_surfaces.surfaces)
                    // Bridges are solids for fill flow, but they are promoted on their own by
                    // collect_span_bridges(); keep them out of the solid footprint.
                    if (surface.is_solid() && ! surface.is_bridge())
                        polygons_append(solid, to_polygons(surface.expolygon));
        const ExPolygons solid_area = span_solid_area(solid, merge_area);

        Surfaces bottom_bridges;
        if (includes_solid)
            bottom_bridges = collect_span_bridges(m_layers, region_id, bottom_idx, top_idx, merge_area);
        Polygons object_bottom;
        if (includes_solid && bottom_idx == 0)
            for (const Surface &surface : m_layers.front()->get_region(region_id)->fill_surfaces.surfaces)
                if (surface.is_bottom() && ! surface.is_bridge())
                    polygons_append(object_bottom, to_polygons(surface.expolygon));
        const ExPolygons object_bottom_area = object_bottom.empty() ?
            ExPolygons{} : intersection_ex(merge_area, union_ex(object_bottom));

        if (void_lower_layers)
            for (size_t layer_idx = bottom_idx; layer_idx < top_idx; ++layer_idx) {
                if (deferred_void)
                    polygons_append((*deferred_void)[layer_idx], to_polygons(merge_area));
                else
                    void_fill(m_layers[layer_idx]->get_region(region_id), merge_area);
            }

        LayerRegion *layerm = m_layers[top_idx]->get_region(region_id);
        // The fine layer above may be swallowed by a later coarse-nozzle slab. Compare against that
        // slab's actual footprint, otherwise an exposed group top keeps the stale internal-solid role.
        const PrintRegionConfig &region_config = layerm->region().config();
        const bool detect_top = spiral_mode || region_config.top_shell_layers.value > 0;
        ExPolygons top_area;
        if (includes_solid && detect_top) {
            top_area = opening_ex(
                diff_ex(solid_area, extrusion_footprint(top_idx + 1, region_id), ApplySafetyOffset::Yes),
                layerm->flow(frExternalPerimeter).scaled_width() / 10.f);
            // The group top keeps the top surfaces typed on the fine grid. process_external_surfaces() grew
            // them into the solid under the material above, so the top pattern reaches the walls there.
            // The slab footprint above only adds faces the fine grid could not see; it must not shrink them.
            Polygons top_polygons = to_polygons(top_area);
            for (const Surface &surface : layerm->fill_surfaces.surfaces)
                if (surface.surface_type == stTop)
                    polygons_append(top_polygons, to_polygons(surface.expolygon));
            top_area = union_ex(top_polygons);
            if (! object_bottom_area.empty())
                top_area = diff_ex(top_area, object_bottom_area);
        }

        Surfaces   kept;
        ExPolygons covered;
        const BoundingBox merge_bbox = get_extents(merge_area);
        kept.reserve(layerm->fill_surfaces.surfaces.size());
        for (const Surface &surface : layerm->fill_surfaces.surfaces) {
            m_print->throw_if_canceled();
            const BoundingBox surface_bbox = get_extents(surface.expolygon);
            const Polygons    clip         = surface_bbox.overlap(merge_bbox) ?
                ClipperUtils::clip_clipper_polygons_with_subject_bbox(merge_area, surface_bbox.inflated(SCALED_EPSILON)) :
                Polygons{};
            if (clip.empty()) {
                kept.emplace_back(surface);
                continue;
            }
            for (ExPolygon &expolygon : diff_ex(ExPolygons{ surface.expolygon }, clip))
                kept.emplace_back(surface, std::move(expolygon));
            expolygons_append(covered, intersection_ex(ExPolygons{ surface.expolygon }, clip));
        }
        if (covered.empty()) {
            if (bottom_idx != 0)
                return;
            // The first-band wall may consume the entire narrow slice. Fall back to the cavity left by
            // perimeter generation, not the full slice, or infill will overlap the merged wall.
            covered = intersection_ex(merge_area, layerm->fill_expolygons);
            if (covered.empty())
                return;
        } else {
            covered = union_ex(to_polygons(covered));
        }

        // A merged extrusion is supported below the group bottom. Preserve bridge surfaces from that
        // layer on the group top; otherwise the retained contours inside the span hide the void below.
        // The visible face is the exception: an internal bridge exists only to carry the solid shell
        // above it, and the group top is that shell. Merging both into one extrusion is the same as
        // slicing the shell at the merged height, which is a plain top surface over sparse infill.
        Surfaces promoted_bridges;
        Polygons bridge_claimed;
        for (const Surface &surface : bottom_bridges) {
            ExPolygons bridge_area = intersection_ex(ExPolygons{ surface.expolygon }, covered);
            if (! top_area.empty())
                bridge_area = diff_ex(bridge_area, top_area);
            if (! bridge_claimed.empty())
                bridge_area = diff_ex(bridge_area, union_ex(bridge_claimed));
            for (ExPolygon &expolygon : bridge_area) {
                promoted_bridges.emplace_back(surface, std::move(expolygon));
                Surface &promoted = promoted_bridges.back();
                promoted.thickness = merged_height;
                promoted.thickness_layers = (unsigned short)(top_idx - bottom_idx + 1);
                polygons_append(bridge_claimed, to_polygons(promoted.expolygon));
            }
        }
        ExPolygons remaining = diff_ex(covered, union_ex(bridge_claimed));

        // A first band has one extrusion representing the complete slab. Bottom contact wins where its
        // top and bottom faces overlap, matching detect_surfaces_type().
        ExPolygons top_fill = intersection_ex(remaining, top_area);
        ExPolygons bottom_fill = diff_ex(intersection_ex(remaining, object_bottom_area), top_fill);
        Polygons visible_fill = to_polygons(bottom_fill);
        polygons_append(visible_fill, to_polygons(top_fill));
        ExPolygons solid_fill = diff_ex(intersection_ex(remaining, solid_area), union_ex(visible_fill));
        Polygons claimed = bridge_claimed;
        polygons_append(claimed, to_polygons(bottom_fill));
        polygons_append(claimed, to_polygons(top_fill));
        polygons_append(claimed, to_polygons(solid_fill));
        ExPolygons sparse_fill = includes_sparse ? diff_ex(covered, union_ex(claimed)) : ExPolygons{};

        Surface templ(stInternal, ExPolygon());
        templ.thickness = merged_height;
        templ.thickness_layers = (unsigned short)(top_idx - bottom_idx + 1);

        layerm->fill_surfaces.set(std::move(kept));
        layerm->fill_surfaces.append(std::move(promoted_bridges));
        if (! bottom_fill.empty()) {
            templ.surface_type = stBottom;
            layerm->fill_surfaces.append(std::move(bottom_fill), templ);
        }
        if (! top_fill.empty()) {
            templ.surface_type = stTop;
            layerm->fill_surfaces.append(std::move(top_fill), templ);
        }
        if (! solid_fill.empty()) {
            templ.surface_type = stInternalSolid;
            layerm->fill_surfaces.append(std::move(solid_fill), templ);
        }
        if (! sparse_fill.empty()) {
            templ.surface_type = stInternal;
            layerm->fill_surfaces.append(std::move(sparse_fill), templ);
        }
    };

    for (size_t region_id = 0; region_id < region_count; ++region_id) {
        m_print->throw_if_canceled();
        const PrintRegionConfig &config = this->printing_region(region_id).config();
        const unsigned int wall_filament   = (unsigned int) config.outer_wall_filament_id.value;
        const unsigned int sparse_filament = (unsigned int) config.sparse_infill_filament_id.value;
        const unsigned int solid_filament  = (unsigned int) config.internal_solid_filament_id.value;

        const double wall_nozzle   = nozzle_diameter_for_filament(print_config, wall_filament);
        const double sparse_nozzle = nozzle_diameter_for_filament(print_config, sparse_filament);
        const double solid_nozzle  = nozzle_diameter_for_filament(print_config, solid_filament);
        // Explicit infill combination owns the sparse-infill Z planning. Leave sparse surfaces on the
        // base-layer grid here so combine_infill() can merge them up to their own nozzle diameter.
        const bool sparse_follows_adaptive_bands = ! config.infill_combination.value;
        const bool sparse_uses_wall_nozzle = sparse_follows_adaptive_bands &&
                                             std::abs(sparse_nozzle - wall_nozzle) <= EPSILON;
        const bool solid_uses_wall_nozzle  = std::abs(solid_nozzle - wall_nozzle) <= EPSILON;

        // Reuse each wall group-top patch as the XY/Z range for fill roles that share the wall nozzle.
        // inherit_wall_column: sparse and solid both use that nozzle, so lower layers inherit the whole
        // wall column (they may already be void after the wall merge) and leftover fill inside the column
        // is voided so it cannot overlap the thick wall. Otherwise only the matching roles are collected.
        auto merge_fill_along_wall_patches = [&](bool includes_sparse, bool includes_solid, bool inherit_wall_column) {
            for (size_t layer_idx = 0; layer_idx < layer_count; ++layer_idx) {
                for (const AdaptiveMergePatch &wall_patch :
                     m_layers[layer_idx]->get_region(region_id)->adaptive_merge_patches) {
                    if (! wall_patch.group_top)
                        continue;
                    m_print->throw_if_canceled();

                    if (wall_patch.area().empty()) {
                        // A local orphan suppresses only the XY footprint that failed planning. Legacy empty
                        // markers without such a footprint still mean that the complete region is suppressed.
                        const ExPolygons &suppressed_patch_area = wall_patch.suppressed_area();
                        const bool        has_suppressed_area   = wall_patch.has_suppressed_area();
                        // An explicitly empty local footprint means this orphan has no geometry on the
                        // current layer. It is not the legacy whole-region marker represented by "unset".
                        if (has_suppressed_area && suppressed_patch_area.empty())
                            continue;
                        for (size_t idx = wall_patch.bottom_idx; idx <= wall_patch.top_idx; ++ idx) {
                            LayerRegion *suppressed = m_layers[idx]->get_region(region_id);
                            if (inherit_wall_column) {
                                if (has_suppressed_area)
                                    void_fill(suppressed, suppressed_patch_area);
                                else
                                    void_whole_fill(suppressed);
                                continue;
                            }
                            Polygons same_nozzle_fill;
                            for (const Surface &surface : suppressed->fill_surfaces.surfaces) {
                                const bool sparse_surface = surface.surface_type == stInternal;
                                if ((includes_sparse && sparse_surface) || (includes_solid && surface.is_solid()))
                                    polygons_append(same_nozzle_fill, to_polygons(surface.expolygon));
                            }
                            if (! same_nozzle_fill.empty()) {
                                ExPolygons area = union_ex(same_nozzle_fill);
                                if (has_suppressed_area)
                                    area = intersection_ex(area, suppressed_patch_area);
                                void_fill(suppressed, area);
                            }
                        }
                        continue;
                    }

                    // The fill follows the wall band, it is not planned again: the wall is extruded on the
                    // group top and nowhere else, so its fill has to land on exactly that layer. Like the
                    // wall, the first band keeps the true first layer; later bands keep their top layer.
                    const LayerRegion *layerm =
                        m_layers[wall_patch.bottom_idx == 0 ? 0 : wall_patch.top_idx]->get_region(region_id);
                    ExPolygons         fill_area;
                    if (inherit_wall_column) {
                        // Both fill roles use the wall nozzle, so the fill inherits the whole wall column.
                        Polygons blocked;
                        for (const Surface &surface : layerm->fill_surfaces.surfaces)
                            if ((surface.is_bottom() && wall_patch.bottom_idx != 0) ||
                                surface.surface_type == stInternalVoid)
                                polygons_append(blocked, to_polygons(surface.expolygon));
                        fill_area = diff_ex(wall_patch.area(), union_ex(blocked));
                    } else {
                        Polygons eligible;
                        for (const Surface &surface : layerm->fill_surfaces.surfaces) {
                            if ((surface.is_bottom() && wall_patch.bottom_idx != 0) ||
                                surface.surface_type == stInternalVoid)
                                continue;
                            const bool sparse_surface = surface.surface_type == stInternal;
                            if ((includes_sparse && sparse_surface) || (includes_solid && surface.is_solid()))
                                polygons_append(eligible, to_polygons(surface.expolygon));
                        }
                        fill_area = intersection_ex(union_ex(eligible), wall_patch.area());
                    }
                    // With the whole column inherited, the swallowed-layer pass below voids at least the
                    // patch area on every lower layer, which covers fill_area; voiding it here is redundant.
                    if (! fill_area.empty())
                        apply_merged_fill(region_id, wall_patch.bottom_idx, wall_patch.top_idx,
                                          wall_patch.merged_height, fill_area, includes_sparse, includes_solid,
                                          ! inherit_wall_column, nullptr);
                    for (size_t idx = wall_patch.bottom_idx; idx < wall_patch.top_idx; ++idx) {
                        LayerRegion *swallowed = m_layers[idx]->get_region(region_id);
                        // A shape that closes inside the band - the top face of a step, say - has no
                        // counterpart on the group top, so the patch area never reaches it and it is
                        // left behind alone on its own layer, extruded at the base layer height. This
                        // swallowed layer has no walls to go with it: Layer::make_perimeters() drops
                        // those for the whole region, not just inside the patch. Drop every fill role
                        // sharing that nozzle across the region while preserving roles assigned to
                        // another nozzle.
                        //
                        // Local Z repair may grow one slab down over the group top of the band below it.
                        // That layer does extrude its own walls, so only the footprint this slab covers is
                        // swallowed there - clearing the whole region would delete the fill that group top
                        // owns, leaving walls around an empty layer.
                        const bool extrudes_on_its_own = std::any_of(
                            swallowed->adaptive_merge_patches.begin(), swallowed->adaptive_merge_patches.end(),
                            [](const AdaptiveMergePatch &patch) {
                                return patch.group_top && ! patch.area().empty();
                            });
                        if (inherit_wall_column) {
                            if (extrudes_on_its_own)
                                void_fill(swallowed, wall_patch.area());
                            else
                                void_whole_fill(swallowed);
                        } else {
                            Polygons same_nozzle_fill;
                            for (const Surface &surface : swallowed->fill_surfaces.surfaces) {
                                const bool sparse_surface = surface.surface_type == stInternal;
                                if ((includes_sparse && sparse_surface) || (includes_solid && surface.is_solid()))
                                    polygons_append(same_nozzle_fill, to_polygons(surface.expolygon));
                            }
                            if (! same_nozzle_fill.empty()) {
                                ExPolygons area = union_ex(same_nozzle_fill);
                                if (extrudes_on_its_own)
                                    area = intersection_ex(area, wall_patch.area());
                                if (! area.empty())
                                    void_fill(swallowed, area);
                            }
                        }
                    }
                }
            }
        };

        // Three mutually exclusive cases when sparse fill follows adaptive bands:
        //   both roles share the wall nozzle  -> one pass along wall patches, inherit the whole column
        //   exactly one role shares it        -> that role follows wall patches; the other is planned below
        //   neither shares it                 -> both roles are planned independently
        // With explicit infill combination, sparse fill is excluded from all three and handled later.
        if (sparse_uses_wall_nozzle && solid_uses_wall_nozzle) {
            merge_fill_along_wall_patches(true, true, true);
        } else {
            if (sparse_uses_wall_nozzle || solid_uses_wall_nozzle)
                merge_fill_along_wall_patches(sparse_uses_wall_nozzle, solid_uses_wall_nozzle, false);

            struct FillGroup {
                unsigned int filament;
                bool         sparse;
                bool         solid;
            };
            std::vector<FillGroup> fill_groups;
            if (sparse_follows_adaptive_bands && ! sparse_uses_wall_nozzle)
                fill_groups.push_back({ sparse_filament, true, false });
            if (! solid_uses_wall_nozzle) {
                auto group = std::find_if(fill_groups.begin(), fill_groups.end(),
                    [solid_filament](const FillGroup &candidate) { return candidate.filament == solid_filament; });
                if (group == fill_groups.end())
                    fill_groups.push_back({ solid_filament, false, true });
                else
                    group->solid = true;
            }

            // Fill using a nozzle diameter different from the wall gets its own band grid, anchored like
            // every other one. Sparse and solid surfaces share a grid only when they use the same filament;
            // otherwise each tool is decimated on its own.
            for (const FillGroup &group : fill_groups) {
                const double nozzle = nozzle_diameter_for_filament(print_config, group.filament);
                const AdaptiveLayerHeightRange       range     = adaptive_layer_height_range(nozzle);
                const size_t                         band_size = adaptive_layer_band_size(nozzle, min_nozzle, m_slicing_params.layer_height);

                std::vector<ExPolygons> mergeable(layer_count);
                for (size_t layer_idx = 0; layer_idx < layer_count; ++layer_idx) {
                    Polygons eligible;
                    for (const Surface &surface : m_layers[layer_idx]->get_region(region_id)->fill_surfaces.surfaces) {
                        if ((surface.is_bottom() && layer_idx != 0) ||
                            surface.surface_type == stInternalVoid)
                            continue;
                        const bool sparse_surface = surface.surface_type == stInternal;
                        if ((group.sparse && sparse_surface) || (group.solid && surface.is_solid()))
                            polygons_append(eligible, to_polygons(surface.expolygon));
                    }
                    mergeable[layer_idx] = union_ex(eligible);
                }

                const std::vector<AdaptiveLayerBand> bands =
                    build_adaptive_layer_bands(layer_heights, band_size, range, band_tops);
                if (bands.empty())
                    continue;

                // Per-XY bookkeeping drives the residual repair below: it has to know which footprint of a
                // layer is already spoken for.
                std::vector<ExPolygons> carried(layer_count);
                auto mark_carried = [&carried](size_t layer_idx, const ExPolygons &area) {
                    if (area.empty())
                        return;
                    Polygons combined = to_polygons(carried[layer_idx]);
                    polygons_append(combined, to_polygons(area));
                    carried[layer_idx] = union_ex(combined);
                };
                struct PlannedFillPatch {
                    size_t     bottom_idx;
                    size_t     top_idx;
                    double     merged_height;
                    ExPolygons area;
                };
                std::vector<PlannedFillPatch> planned_fill;
                for (const AdaptiveLayerBand &band : bands) {
                    const bool first_band = band.bottom_idx == 0;
                    if (first_band && mergeable.front().empty()) {
                        for (size_t layer_idx = band.bottom_idx; layer_idx <= band.top_idx; ++ layer_idx) {
                            LayerRegion *suppressed = m_layers[layer_idx]->get_region(region_id);
                            Polygons same_nozzle_fill;
                            for (const Surface &surface : suppressed->fill_surfaces.surfaces) {
                                const bool sparse_surface = surface.surface_type == stInternal;
                                if ((group.sparse && sparse_surface) || (group.solid && surface.is_solid()))
                                    polygons_append(same_nozzle_fill, to_polygons(surface.expolygon));
                            }
                            if (! same_nozzle_fill.empty()) {
                                ExPolygons suppressed_area = union_ex(same_nozzle_fill);
                                void_fill(suppressed, suppressed_area);
                                mark_carried(layer_idx, suppressed_area);
                            }
                        }
                        continue;
                    }
                    AdaptiveLayerBand live = band;
                    std::vector<unsigned char> has_material(band.top_idx + 1, 0);
                    for (size_t layer_idx = band.bottom_idx; layer_idx <= band.top_idx; ++ layer_idx)
                        has_material[layer_idx] = ! mergeable[layer_idx].empty();
                    if (! first_band && ! pull_adaptive_band_top_to_material(live, layer_heights, range, has_material))
                        continue;
                    ExPolygons area = mergeable[first_band ? 0 : live.top_idx];
                    if (area.empty())
                        continue;
                    // The wall of this region is still extruded on every layer of the band, so a bottom
                    // shell inside it is a real floor and must survive. Voiding it would drop the surface
                    // the merged fill is laid onto.
                    Polygons blocked;
                    for (size_t layer_idx = live.bottom_idx; layer_idx < live.top_idx; ++ layer_idx)
                        for (const Surface &surface : m_layers[layer_idx]->get_region(region_id)->fill_surfaces.surfaces)
                            if (surface.is_bottom() && live.bottom_idx != 0)
                                polygons_append(blocked, to_polygons(surface.expolygon));
                    if (! blocked.empty())
                        area = diff_ex(area, union_ex(blocked));
                    if (area.empty())
                        continue;

                    for (size_t layer_idx = live.bottom_idx; layer_idx <= live.top_idx; ++ layer_idx)
                        mark_carried(layer_idx, area);
                    planned_fill.push_back(
                        { live.bottom_idx, live.top_idx, live.merged_height, std::move(area) });
                }

                std::vector<ExPolygons> remainder(layer_count);
                for (size_t layer_idx = 0; layer_idx < layer_count; ++ layer_idx) {
                    if (mergeable[layer_idx].empty())
                        continue;
                    remainder[layer_idx] = carried[layer_idx].empty() ?
                        mergeable[layer_idx] : diff_ex(mergeable[layer_idx], carried[layer_idx]);
                }

                // Residuals first form their own shortest band inside the preferred 0.2D..0.7D window.
                // Only what is still too thin after this pass may use the relaxed neighboring-band repair.
                for (size_t top_idx = layer_count; top_idx-- > 0;) {
                    while (! remainder[top_idx].empty()) {
                        ExPolygons common = remainder[top_idx];
                        double     height = 0.;
                        size_t     bottom_idx = top_idx;
                        bool       found = false;
                        for (size_t candidate = top_idx + 1; candidate-- > 0;) {
                            height += layer_heights[candidate];
                            if (height > range.max_height + EPSILON)
                                break;
                            if (candidate != top_idx)
                                common = intersection_ex(common, remainder[candidate]);
                            if (common.empty())
                                break;
                            if (range.contains(height)) {
                                bottom_idx = candidate;
                                found = true;
                                break;
                            }
                        }
                        if (! found)
                            break;
                        // Slivers left by Clipper rounding stay in the remainder and are voided below.
                        common = adaptive_printable_pieces(std::move(common), nozzle);
                        if (common.empty())
                            break;

                        // Commit only after diff_ex() really removed the patch. A patch left in the remainder
                        // would be voided again below, wiping the merged fill just written on its group top.
                        // Without progress nothing is committed: the remainder stays as is for the repair
                        // passes, and whatever they cannot take is voided at the end.
                        std::vector<ExPolygons> shrunk;
                        shrunk.reserve(top_idx - bottom_idx + 1);
                        for (size_t layer_idx = bottom_idx; layer_idx <= top_idx; ++ layer_idx)
                            shrunk.emplace_back(diff_ex(remainder[layer_idx], common));
                        if (area(remainder[top_idx]) - area(shrunk.back()) < 0.9 * area(common))
                            break;

                        for (size_t layer_idx = bottom_idx; layer_idx <= top_idx; ++ layer_idx) {
                            mark_carried(layer_idx, common);
                            remainder[layer_idx] = std::move(shrunk[layer_idx - bottom_idx]);
                        }
                        planned_fill.push_back({ bottom_idx, top_idx, height, std::move(common) });
                        BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] fill remainder region=" << region_id
                                                 << " band=[" << bottom_idx << "," << top_idx << "]"
                                                 << " h=" << height;
                    }
                }

                // Residual-only relaxation: first give the remaining footprint to the slab directly below
                // it. This keeps the new group top on a layer where the residual geometry really exists.
                // Prefer the normal <= 0.7D plan above; only this repair may grow as high as 1.0D.
                for (size_t layer_idx = 0; layer_idx < layer_count; ++ layer_idx) {
                    if (remainder[layer_idx].empty())
                        continue;
                    std::vector<PlannedFillPatch> grown_fill;
                    const size_t planned_count = planned_fill.size();
                    for (size_t planned_idx = 0; planned_idx < planned_count; ++ planned_idx) {
                        if (remainder[layer_idx].empty())
                            break;
                        PlannedFillPatch &patch = planned_fill[planned_idx];
                        if (layer_idx == 0 || patch.top_idx != layer_idx - 1 || patch.area.empty())
                            continue;
                        const double height = patch.merged_height + layer_heights[layer_idx];
                        if (height < range.min_height - EPSILON || height > nozzle + EPSILON)
                            continue;

                        ExPolygons extended_area = intersection_ex(patch.area, remainder[layer_idx]);
                        if (extended_area.empty())
                            continue;
                        ExPolygons remaining_area = diff_ex(patch.area, extended_area);
                        const bool split = ! remaining_area.empty();
                        if (! split) {
                            patch.top_idx       = layer_idx;
                            patch.merged_height = height;
                        } else {
                            grown_fill.push_back(
                                { patch.bottom_idx, layer_idx, height, std::move(extended_area) });
                            patch.area = std::move(remaining_area);
                        }
                        const ExPolygons &claimed_area =
                            split ? grown_fill.back().area : patch.area;
                        mark_carried(layer_idx, claimed_area);
                        remainder[layer_idx] = diff_ex(remainder[layer_idx], claimed_area);
                        BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] fill repair-up region=" << region_id
                                                 << " patch=[" << patch.bottom_idx << "," << layer_idx << "]"
                                                 << " h=" << height
                                                 << (split ? " split" : " whole")
                                                 << (height > range.max_height + EPSILON ?
                                                     " RELAXED_MAX" : "");
                    }
                    for (PlannedFillPatch &grown : grown_fill)
                        planned_fill.emplace_back(std::move(grown));
                }

                // Anything not accepted from below gets one more chance to extend the slab directly above
                // it downwards, under the same residual-only 1.0D ceiling.
                for (size_t layer_idx = layer_count; layer_idx-- > 0;) {
                    if (remainder[layer_idx].empty())
                        continue;
                    std::vector<PlannedFillPatch> grown_fill;
                    const size_t planned_count = planned_fill.size();
                    for (size_t planned_idx = 0; planned_idx < planned_count; ++ planned_idx) {
                        if (remainder[layer_idx].empty())
                            break;
                        PlannedFillPatch &patch = planned_fill[planned_idx];
                        if (patch.bottom_idx != layer_idx + 1 || patch.area.empty())
                            continue;
                        const double height = patch.merged_height + layer_heights[layer_idx];
                        if (height < range.min_height - EPSILON || height > nozzle + EPSILON)
                            continue;

                        ExPolygons extended_area = intersection_ex(patch.area, remainder[layer_idx]);
                        if (extended_area.empty())
                            continue;
                        ExPolygons remaining_area = diff_ex(patch.area, extended_area);
                        const bool split = ! remaining_area.empty();
                        if (! split) {
                            patch.bottom_idx    = layer_idx;
                            patch.merged_height = height;
                        } else {
                            grown_fill.push_back(
                                { layer_idx, patch.top_idx, height, std::move(extended_area) });
                            patch.area = std::move(remaining_area);
                        }
                        const ExPolygons &claimed_area =
                            split ? grown_fill.back().area : patch.area;
                        mark_carried(layer_idx, claimed_area);
                        remainder[layer_idx] = diff_ex(remainder[layer_idx], claimed_area);
                        BOOST_LOG_TRIVIAL(debug) << "[adaptive_merge] fill repair region=" << region_id
                                                 << " patch=[" << layer_idx << "," << patch.top_idx << "]"
                                                 << " h=" << height
                                                 << (split ? " split" : " whole")
                                                 << (height > range.max_height + EPSILON ?
                                                     " RELAXED_MAX" : "");
                    }
                    for (PlannedFillPatch &grown : grown_fill)
                        planned_fill.emplace_back(std::move(grown));
                }

                // Planned patches never overlap on a layer (see carried above), and apply_merged_fill() only
                // reads a layer inside its own merge area, so the swallowed-layer voids of every patch can be
                // collected and applied once per layer instead of once per patch.
                std::vector<Polygons> deferred_void(layer_count);
                for (const PlannedFillPatch &patch : planned_fill)
                    apply_merged_fill(region_id, patch.bottom_idx, patch.top_idx, patch.merged_height,
                                      patch.area, group.sparse, group.solid, true, &deferred_void);

                // A footprint that exists for less than this nozzle's minimum printable height cannot be
                // assigned to any neighboring band. This branch plans fill whose nozzle differs from the
                // wall nozzle, so another XY patch touching the layer does not make this remainder legal:
                // leaving it behind would extrude it at the base layer height.
                for (size_t layer_idx = 0; layer_idx < layer_count; ++ layer_idx) {
                    if (! remainder[layer_idx].empty())
                        polygons_append(deferred_void[layer_idx], to_polygons(remainder[layer_idx]));
                    if (! deferred_void[layer_idx].empty())
                        void_fill(m_layers[layer_idx]->get_region(region_id), union_ex(deferred_void[layer_idx]));
                }
            }
        }
    }
}

// combine fill surfaces across layers to honor the "infill every N layers" option
// Idempotence of this method is guaranteed by the fact that we don't remove things from
// fill_surfaces but we only turn them into VOID surfaces, thus preserving the boundaries.
void PrintObject::combine_infill()
{
    // Work on each region separately.
    for (size_t region_id = 0; region_id < this->num_printing_regions(); ++ region_id) {
        const PrintRegion &region = this->printing_region(region_id);
        //BBS
        const bool enable_combine_infill = region.config().infill_combination.value;
        if (enable_combine_infill == false || region.config().sparse_infill_density == 0.)
            continue;

        // Support internal solid infill when sparse_infill_density is 100%
        const bool          use_solid_infill = fabs(region.config().sparse_infill_density.value - 100.) < EPSILON;
        const SurfaceType   surface_type     = use_solid_infill ? stInternalSolid : stInternal;
        const InfillPattern infill_pattern   = use_solid_infill ? region.config().internal_solid_infill_pattern :
                                                                  region.config().sparse_infill_pattern;

        // Limit the number of combined layers to the maximum height allowed by this regions' nozzle.
        //FIXME limit the layer height to max_layer_height
        double nozzle_diameter = std::min(
            nozzle_diameter_for_filament(this->print()->config(), region.config().sparse_infill_filament_id.value, this->print()->filament_map_assigns_tools()),
            nozzle_diameter_for_filament(this->print()->config(), region.config().internal_solid_filament_id.value, this->print()->filament_map_assigns_tools()));
        
        //Orca: Limit combination of infill to up to infill_combination_max_layer_height
        const double infill_combination_max_layer_height = region.config().infill_combination_max_layer_height.get_abs_value(nozzle_diameter);
        nozzle_diameter = infill_combination_max_layer_height > 0 ? std::min(infill_combination_max_layer_height, nozzle_diameter) : nozzle_diameter;
        
        // define the combinations
        std::vector<size_t> combine(m_layers.size(), 0);
        {
            double current_height = 0.;
            size_t num_layers = 0;
            for (size_t layer_idx = 0; layer_idx < m_layers.size(); ++ layer_idx) {
                m_print->throw_if_canceled();
                const Layer *layer = m_layers[layer_idx];
                if (layer->id() == 0)
                    // Skip first print layer (which may not be first layer in array because of raft).
                    continue;
                // Check whether the combination of this layer with the lower layers' buffer
                // would exceed max layer height or max combined layer count.
                // BBS: automatically calculate how many layers should be combined
                if (current_height + layer->height >= nozzle_diameter + EPSILON) {
                    // Append combination to lower layer (none for the first object layer above a raft).
                    if (layer_idx > 0)
                        combine[layer_idx - 1] = num_layers;
                    current_height = 0.;
                    num_layers = 0;
                }
                current_height += layer->height;
                ++ num_layers;
            }

            // Append lower layers (if any) to uppermost layer.
            combine[m_layers.size() - 1] = num_layers;
        }

        // loop through layers to which we have assigned layers to combine
        for (size_t layer_idx = 0; layer_idx < m_layers.size(); ++ layer_idx) {
            m_print->throw_if_canceled();
            size_t num_layers = combine[layer_idx];
			if (num_layers <= 1)
                continue;
            // Get all the LayerRegion objects to be combined.
            std::vector<LayerRegion*> layerms;
            layerms.reserve(num_layers);
			for (size_t i = layer_idx + 1 - num_layers; i <= layer_idx; ++ i)
                layerms.emplace_back(m_layers[i]->regions()[region_id]);
            // We need to perform a multi-layer intersection, so let's split it in pairs.
            // Initialize the intersection with the candidates of the lowest layer.
            ExPolygons intersection = to_expolygons(layerms.front()->fill_surfaces.filter_by_type(surface_type));
            // Start looping from the second layer and intersect the current intersection with it.
            for (size_t i = 1; i < layerms.size(); ++ i)
                intersection = intersection_ex(layerms[i]->fill_surfaces.filter_by_type(surface_type), intersection);
            double area_threshold = layerms.front()->infill_area_threshold();
            if (! intersection.empty() && area_threshold > 0.)
                intersection.erase(std::remove_if(intersection.begin(), intersection.end(),
                    [area_threshold](const ExPolygon &expoly) { return expoly.area() <= area_threshold; }),
                    intersection.end());
            if (intersection.empty())
                continue;
//            Slic3r::debugf "  combining %d %s regions from layers %d-%d\n",
//                scalar(@$intersection),
//                ($type == stInternal ? 'internal' : 'internal-solid'),
//                $layer_idx-($every-1), $layer_idx;
            // intersection now contains the regions that can be combined across the full amount of layers,
            // so let's remove those areas from all layers.
            Polygons intersection_with_clearance;
            intersection_with_clearance.reserve(intersection.size());
            float clearance_offset =
                0.5f * layerms.back()->flow(frPerimeter).scaled_width() +
             // Because fill areas for rectilinear and honeycomb are grown
             // later to overlap perimeters, we need to counteract that too.
                ((infill_pattern == ipRectilinear   ||
                  infill_pattern == ipMonotonic     ||
                  infill_pattern == ipGrid          ||
                  infill_pattern == ipLateralLattice     ||
                  infill_pattern == ipLine          ||
                  infill_pattern == ipHoneycomb     ||
                  infill_pattern == ipLateralHoneycomb) ? 1.5f : 0.5f) *
                    layerms.back()->flow(frSolidInfill).scaled_width();
            for (ExPolygon &expoly : intersection)
                polygons_append(intersection_with_clearance, offset(expoly, clearance_offset));
            for (LayerRegion *layerm : layerms) {
                Polygons internal = to_polygons(std::move(layerm->fill_surfaces.filter_by_type(surface_type)));
                layerm->fill_surfaces.remove_type(surface_type);
                layerm->fill_surfaces.append(diff_ex(internal, intersection_with_clearance), surface_type);
                if (layerm == layerms.back()) {
                    // Apply surfaces back with adjusted depth to the uppermost layer.
                    Surface templ(surface_type, ExPolygon());
                    templ.thickness = 0.;
                    for (LayerRegion *layerm2 : layerms)
                        templ.thickness += layerm2->layer()->height;
                    templ.thickness_layers = (unsigned short)layerms.size();
                    layerm->fill_surfaces.append(intersection, templ);
                } else {
                    // Save void surfaces.
                    layerm->fill_surfaces.append(
                        intersection_ex(internal, intersection_with_clearance),
                        stInternalVoid);
                }
            }
        }
    }
}

void PrintObject::_generate_support_material()
{
    if (is_tree(m_config.support_type.value)) {
        // Mixed nozzle sizes: the slim, strong and hybrid trees come from Bambu Studio's tree support, which folds
        // the branches onto each nozzle's band grid. Organic trees and every other print keep Orca's generator.
        if (this->print()->uses_multiple_nozzle_diameters() && SupportParameters(*this).support_style != smsTreeOrganic) {
            MultiDiameterTree::TreeSupport tree_support(*this, m_slicing_params);
            tree_support.throw_on_cancel = [this]() { this->throw_if_canceled(); };
            tree_support.generate();
        } else {
            TreeSupport tree_support(*this, m_slicing_params);
            tree_support.throw_on_cancel = [this]() { this->throw_if_canceled(); };
            tree_support.generate();
        }
    }
    else {
        // The normal generator anchors its layer grid at the slicing frame origin
        // (SlicingParameters: first layer at first_print_layer_height, raft at
        // z = 0), so it has to see the object layers in that frame.  On a belt the
        // object layers carry the global Z offset (PrintObject::slice()), which is
        // negative for the leading half of the belt: a top contact below z = 0
        // then turns the intermediate-layer count negative and the generator
        // allocates layers until memory runs out.  Lift the offset off the object
        // layers and the belt floor for the duration of the run and put it back
        // on everything, including the new support layers, afterwards (organic
        // tree support is shifted the same way below).
        const double global_z = m_belt_global_z_offset;
        const bool   unshift  = std::abs(global_z) > EPSILON;
        auto shift_object_frame = [this, global_z](double sign) {
            for (Layer *layer : m_layers)
                layer->print_z += sign * global_z;
            m_slicing_params.belt_floor_z_shift += sign * global_z;
        };
        if (unshift)
            shift_object_frame(-1.);
        try {
            PrintObjectSupportMaterial support_material(this, m_slicing_params);
            support_material.generate(*this);
        } catch (...) {
            if (unshift)
                shift_object_frame(1.);
            throw;
        }
        if (unshift) {
            shift_object_frame(1.);
            for (SupportLayer *sl : m_support_layers)
                sl->print_z += global_z;
        }
    }
    // Global Z offset for support layers:
    // - Normal support: generated in the object frame above and shifted afterwards.
    // - Non-organic tree support (slim/strong/hybrid): plan_layer_heights() reads
    //   from globally-offset object layers, so support layers already have it.
    // - Organic tree support: generate_tree_support_3D() computes its own Z values
    //   independently and does NOT inherit the offset — apply it here.
    // Belt floor polygon clipping for non-organic tree support is done inside
    // draw_circles() before area_groups and toolpaths are built.
    if (is_tree(m_config.support_type.value) && std::abs(m_belt_global_z_offset) > EPSILON) {
        // Resolve effective support style (same logic as SupportParameters).
        auto style = m_config.support_style.value;
        if (style == smsDefault)
            style = smsTreeOrganic;
        if (style == smsTreeOrganic) {
            for (SupportLayer *sl : m_support_layers)
                sl->print_z += m_belt_global_z_offset;
        }
    }

}

// BBS
#define SUPPORT_SURFACES_OFFSET_PARAMETERS jtSquare, 0.
#define SUPPORT_MATERIAL_MARGIN 1.2
template<typename PolysType>
void PrintObject::remove_bridges_from_contacts(
    const Layer* lower_layer,
    const Layer* current_layer,
    float extrusion_width,
    PolysType* overhang_regions,
    float max_bridge_length,
    bool break_bridge,
    std::vector<std::pair<ExPolygon, int>>* overhang_regions_with_type)
{
    // Extrusion width accounts for the roundings of the extrudates.
    // It is the maximum widh of the extrudate.
    float fw = extrusion_width;
    Lines overhang_perimeters = to_lines(*overhang_regions);
    auto layer_regions = current_layer->regions();
    Polygons lower_layer_polygons = to_polygons(lower_layer->lslices);
    const PrintObjectConfig& object_config = current_layer->object()->config();

    Polygons all_bridges;
    for (LayerRegion* layerm : layer_regions)
    {
        Polygons bridges;
        // Surface supporting this layer, expanded by 0.5 * nozzle_diameter, as we consider this kind of overhang to be sufficiently supported.
        Polygons lower_grown_slices = offset(lower_layer_polygons,
            //FIXME to mimic the decision in the perimeter generator, we should use half the external perimeter width.
            0.5f * fw, SUPPORT_SURFACES_OFFSET_PARAMETERS);
        Polylines overhang_perimeters = diff_pl(layerm->perimeters.as_polylines(), lower_grown_slices);
        // only consider straight overhangs
            // only consider overhangs having endpoints inside layer's slices
            // convert bridging polylines into polygons by inflating them with their thickness
            // since we're dealing with bridges, we can't assume width is larger than spacing,
            // so we take the largest value and also apply safety offset to be ensure no gaps
            // are left in between
        Flow bridge_flow = layerm->bridging_flow(frPerimeter, object_config.thick_bridges);
        float w = float(std::max(bridge_flow.scaled_width(), bridge_flow.scaled_spacing()));
        for (Polyline& polyline : overhang_perimeters)
            if (polyline.is_straight()) {
                // This is a bridge
                polyline.extend_start(fw);
                polyline.extend_end(fw);
                // Is the straight perimeter segment supported at both sides?
                Point pts[2] = { polyline.first_point(), polyline.last_point() };
                bool  supported[2] = { false, false };
                for (size_t i = 0; i < lower_layer->lslices.size() && !(supported[0] && supported[1]); ++i)
                    for (int j = 0; j < 2; ++j)
                        if (!supported[j] && lower_layer->lslices_bboxes[i].contains(pts[j]) && lower_layer->lslices[i].contains(pts[j]))
                            supported[j] = true;
                if (supported[0] && supported[1]) {
                    Polylines lines;
                    if (polyline.length() > max_bridge_length + 10) {
                        if (break_bridge) {
                            // equally divide the polyline
                            float len = polyline.length() / ceil(polyline.length() / max_bridge_length);
                            lines = polyline.equally_spaced_lines(len);
                            for (auto& line : lines) {
                                if (line.is_valid())
                                    line.clip_start(fw);
                                if (line.is_valid())
                                    line.clip_end(fw);
                            }
                        }
                    }
                    else
                        lines.push_back(polyline);
                    // Offset a polyline into a thick line.
                    polygons_append(bridges, offset(lines, 0.5f * w + 10.f));
                }
            }
        bridges = union_(bridges);

        // remove the entire bridges and only support the unsupported edges
        //FIXME the brided regions are already collected as layerm->bridged. Use it?
        for (const Surface& surface : layerm->fill_surfaces.surfaces)
            if (surface.surface_type == stBottomBridge && surface.bridge_angle != -1) {
                auto bbox      = get_extents(surface.expolygon);
                auto bbox_size = bbox.size();
                if (bbox_size[0] < max_bridge_length && bbox_size[1] < max_bridge_length)
                    polygons_append(bridges, surface.expolygon);
                else {
                    if (break_bridge) {
                        Polygons holes;
                        coord_t  x0 = bbox.min.x();
                        coord_t  x1 = bbox.max.x();
                        coord_t  y0 = bbox.min.y();
                        coord_t  y1 = bbox.max.y();
                        const int grid_lw = int(w/2); // grid line width

                        Vec2f bridge_direction{ cos(surface.bridge_angle),sin(surface.bridge_angle) };
                        if (fabs(bridge_direction(0)) > fabs(bridge_direction(1)))
                        {   // cut bridge along x-axis if bridge direction is aligned to x-axis more than to y-axis
                            // Note: surface.bridge_angle may be pi, so we can't compare it to 0 & pi/2.
                            int step = bbox_size(0) / ceil(bbox_size(0) / max_bridge_length);
                            for (int x = x0 + step; x < x1; x += step) {
                                Polygon poly;
                                poly.points = {Point(x - grid_lw, y0), Point(x + grid_lw, y0), Point(x + grid_lw, y1), Point(x - grid_lw, y1)};
                                holes.emplace_back(poly);
                            }
                        } else {
                            int step = bbox_size(1) / ceil(bbox_size(1) / max_bridge_length);
                            for (int y = y0 + step; y < y1; y += step) {
                                Polygon poly;
                                poly.points = {Point(x0, y - grid_lw), Point(x0, y + grid_lw), Point(x1, y + grid_lw), Point(x1, y - grid_lw)};
                                holes.emplace_back(poly);
                            }
                        }
                        auto expoly = diff_ex(surface.expolygon, holes);
                        polygons_append(bridges, expoly);
                    }
                }
            }
        //FIXME add the gap filled areas. Extrude the gaps with a bridge flow?
        // Remove the unsupported ends of the bridges from the bridged areas.
        //FIXME add supports at regular intervals to support long bridges!
        bridges = diff(bridges,
            // Offset unsupported edges into polygons.
            offset(layerm->unsupported_bridge_edges, scale_(SUPPORT_MATERIAL_MARGIN), SUPPORT_SURFACES_OFFSET_PARAMETERS));
        append(all_bridges, bridges);
    }
    if (typeid(overhang_regions) == typeid(ExPolygons*)) {
        *(ExPolygons*)overhang_regions = diff_ex(*overhang_regions, all_bridges, ApplySafetyOffset::Yes);
    }
    else if (typeid(overhang_regions) == typeid(Polygons*)) {
        *(Polygons*)overhang_regions = diff(*overhang_regions, all_bridges, ApplySafetyOffset::Yes);
    }

    // Keep an optional typed overhang list in sync by diffing against the same bridge set.
    // Skip items whose bbox doesn't overlap the bridges bbox to avoid unnecessary Clipper calls.
    if (overhang_regions_with_type && !overhang_regions_with_type->empty() && !all_bridges.empty()) {
        BoundingBox bridges_bbox = get_extents(all_bridges);
        std::vector<std::pair<ExPolygon, int>> kept;
        kept.reserve(overhang_regions_with_type->size());
        bool any_trimmed = false;
        for (auto &overhang_part : *overhang_regions_with_type) {
            BoundingBox part_bbox = get_extents(overhang_part.first);
            if (!bridges_bbox.overlap(part_bbox)) {
                kept.emplace_back(std::move(overhang_part.first), overhang_part.second);
                continue;
            }
            ExPolygons remaining = diff_ex(ExPolygons{overhang_part.first}, all_bridges, ApplySafetyOffset::Yes);
            any_trimmed = true;
            for (auto &expoly : remaining)
                kept.emplace_back(std::move(expoly), overhang_part.second);
        }
        if (any_trimmed)
            *overhang_regions_with_type = std::move(kept);
    }
}

template void PrintObject::remove_bridges_from_contacts<ExPolygons>(
    const Layer* lower_layer,
    const Layer* current_layer,
    float extrusion_width,
    ExPolygons* overhang_regions,
    float max_bridge_length, bool break_bridge,
    std::vector<std::pair<ExPolygon, int>>* overhang_regions_with_type);
template void PrintObject::remove_bridges_from_contacts<Polygons>(
    const Layer* lower_layer,
    const Layer* current_layer,
    float extrusion_width,
    Polygons* overhang_regions,
    float max_bridge_length, bool break_bridge,
    std::vector<std::pair<ExPolygon, int>>* overhang_regions_with_type);


SupportNecessaryType PrintObject::is_support_necessary()
{
    const double cantilevel_dist_thresh = scale_(6);

    TreeSupport tree_support(*this, m_slicing_params);
    tree_support.support_type = SupportType::stTreeAuto; // need to set support type to fully utilize the power of feature detection
    tree_support.detect_overhangs(true);
    this->clear_support_layers();
    if (tree_support.has_sharp_tails)
        return SharpTail;
    else if (tree_support.has_cantilever && tree_support.max_cantilever_dist > cantilevel_dist_thresh)
        return Cantilever;

    return NoNeedSupp;
}

static void project_triangles_to_slabs(ConstLayerPtrsAdaptor layers, const indexed_triangle_set &custom_facets, const Transform3f &tr, bool seam, std::vector<Polygons> &out)
{
    if (custom_facets.indices.empty())
        return;

    const float tr_det_sign = (tr.matrix().determinant() > 0. ? 1.f : -1.f);

    // The projection will be at most a pentagon. Let's minimize heap
    // reallocations by saving in in the following struct.
    // Points are used so that scaling can be done in parallel
    // and they can be moved from to create an ExPolygon later.
    struct LightPolygon {
        LightPolygon() { pts.reserve(5); }
        LightPolygon(const std::array<Vec2f, 3>& tri) {
            pts.reserve(3);
            pts.emplace_back(scaled<coord_t>(tri.front()));
            pts.emplace_back(scaled<coord_t>(tri[1]));
            pts.emplace_back(scaled<coord_t>(tri.back()));
        }

        Points pts;

        void add(const Vec2f& pt) {
            pts.emplace_back(scaled<coord_t>(pt));
            assert(pts.size() <= 5);
        }
    };

    // Structure to collect projected polygons. One element for each triangle.
    // Saves vector of polygons and layer_id of the first one.
    struct TriangleProjections {
        size_t first_layer_id;
        std::vector<LightPolygon> polygons;
    };

    // Vector to collect resulting projections from each triangle.
    std::vector<TriangleProjections> projections_of_triangles(custom_facets.indices.size());

    // Iterate over all triangles.
    tbb::parallel_for(
        tbb::blocked_range<size_t>(0, custom_facets.indices.size()),
        [&custom_facets, &tr, tr_det_sign, seam, layers, &projections_of_triangles](const tbb::blocked_range<size_t>& range) {
        for (size_t idx = range.begin(); idx < range.end(); ++ idx) {

        std::array<Vec3f, 3> facet;

        // Transform the triangle into worlds coords.
        for (int i=0; i<3; ++i)
            facet[i] = tr * custom_facets.vertices[custom_facets.indices[idx](i)];

        // Ignore triangles with upward-pointing normal. Don't forget about mirroring.
        float z_comp = (facet[1]-facet[0]).cross(facet[2]-facet[0]).z();
        if (! seam && tr_det_sign * z_comp > 0.)
            continue;

        // The algorithm does not process vertical triangles, but it should for seam.
        // In that case, tilt the triangle a bit so the projection does not degenerate.
        if (seam && z_comp == 0.f)
            facet[0].x() += float(EPSILON);

        // Sort the three vertices according to z-coordinate.
        std::sort(facet.begin(), facet.end(),
                  [](const Vec3f& pt1, const Vec3f&pt2) {
                      return pt1.z() < pt2.z();
                  });

        std::array<Vec2f, 3> trianglef;
        for (int i=0; i<3; ++i)
            trianglef[i] = to_2d(facet[i]);

        // Find lowest slice not below the triangle.
        auto it = std::lower_bound(layers.begin(), layers.end(), facet[0].z()+EPSILON,
                      [](const Layer* l1, float z) {
                           return l1->slice_z < z;
                      });

        // Count how many projections will be generated for this triangle
        // and allocate respective amount in projections_of_triangles.
        size_t first_layer_id = projections_of_triangles[idx].first_layer_id = it - layers.begin();
        size_t last_layer_id  = first_layer_id;
        // The cast in the condition below is important. The comparison must
        // be an exact opposite of the one lower in the code where
        // the polygons are appended. And that one is on floats.
        while (last_layer_id + 1 < layers.size()
            && float(layers[last_layer_id]->slice_z) <= facet[2].z())
            ++last_layer_id;

        if (first_layer_id == last_layer_id) {
            // The triangle fits just a single slab, just project it. This also avoids division by zero for horizontal triangles.
            float dz = facet[2].z() - facet[0].z();
            assert(dz >= 0);
            // The face is nearly horizontal and it crosses the slicing plane at first_layer_id - 1.
            // Rather add this face to both the planes.
            bool add_below = dz < float(2. * EPSILON) && first_layer_id > 0 && layers[first_layer_id - 1]->slice_z > facet[0].z() - EPSILON;
            projections_of_triangles[idx].polygons.reserve(add_below ? 2 : 1);
            projections_of_triangles[idx].polygons.emplace_back(trianglef);
            if (add_below) {
                -- projections_of_triangles[idx].first_layer_id;
                projections_of_triangles[idx].polygons.emplace_back(trianglef);
            }
            continue;
        }

        projections_of_triangles[idx].polygons.resize(last_layer_id - first_layer_id + 1);

        // Calculate how to move points on triangle sides per unit z increment.
        Vec2f ta(trianglef[1] - trianglef[0]);
        Vec2f tb(trianglef[2] - trianglef[0]);
        ta *= 1.f/(facet[1].z() - facet[0].z());
        tb *= 1.f/(facet[2].z() - facet[0].z());

        // Projection on current slice will be built directly in place.
        LightPolygon* proj = &projections_of_triangles[idx].polygons[0];
        proj->add(trianglef[0]);

        bool passed_first = false;
        bool stop = false;

        // Project a sub-polygon on all slices intersecting the triangle.
        while (it != layers.end()) {
            const float z = float((*it)->slice_z);

            // Projections of triangle sides intersections with slices.
            // a moves along one side, b tracks the other.
            Vec2f a;
            Vec2f b;

            // If the middle vertex was already passed, append the vertex
            // and use ta for tracking the remaining side.
            if (z > facet[1].z() && ! passed_first) {
                proj->add(trianglef[1]);
                ta = trianglef[2]-trianglef[1];
                ta *= 1.f/(facet[2].z() - facet[1].z());
                passed_first = true;
            }

            // This slice is above the triangle already.
            if (z > facet[2].z() || it+1 == layers.end()) {
                proj->add(trianglef[2]);
                stop = true;
            }
            else {
                // Move a, b along the side it currently tracks to get
                // projected intersection with current slice.
                a = passed_first ? (trianglef[1]+ta*(z-facet[1].z()))
                                 : (trianglef[0]+ta*(z-facet[0].z()));
                b = trianglef[0]+tb*(z-facet[0].z());
                proj->add(a);
                proj->add(b);
            }

           if (stop)
                break;

            // Advance to the next layer.
            ++it;
            ++proj;
            assert(proj <= &projections_of_triangles[idx].polygons.back() );

            // a, b are first two points of the polygon for the next layer.
            proj->add(b);
            proj->add(a);
        }
    }
    }); // end of parallel_for

    // Make sure that the output vector can be used.
    out.resize(layers.size());

    // Now append the collected polygons to respective layers.
    for (auto& trg : projections_of_triangles) {
        int layer_id = int(trg.first_layer_id);
        for (LightPolygon &poly : trg.polygons) {
            if (layer_id >= int(out.size()))
                break; // part of triangle could be projected above top layer
            assert(! poly.pts.empty());
            // The resulting triangles are fed to the Clipper library, which seem to handle flipped triangles well.
//                if (cross2(Vec2d((poly.pts[1] - poly.pts[0]).cast<double>()), Vec2d((poly.pts[2] - poly.pts[1]).cast<double>())) < 0)
//                    std::swap(poly.pts.front(), poly.pts.back());

            out[layer_id].emplace_back(std::move(poly.pts));
            ++layer_id;
        }
    }
}

void PrintObject::project_and_append_custom_facets(
        bool seam, EnforcerBlockerType type, std::vector<Polygons>& out, std::vector<std::pair<Vec3f, Vec3f>>* vertical_points) const
{
    const Transform3d object_trafo = this->trafo_sliced();
    for (const ModelVolume* mv : this->model_object()->volumes)
        if (mv->is_model_part()) {
            const indexed_triangle_set custom_facets = seam
                    ? mv->seam_facets.get_facets_strict(*mv, type)
                    : mv->supported_facets.get_facets_strict(*mv, type);
            if (! custom_facets.indices.empty()) {
                if (seam)
                    project_triangles_to_slabs(this->layers(), custom_facets,
                        (object_trafo * mv->get_matrix()).cast<float>(),
                        seam, out);
                else {
                    std::vector<Polygons> projected;
                    // Support blockers or enforcers. Project downward facing painted areas upwards to their respective slicing plane.
                    slice_mesh_slabs(custom_facets, zs_from_layers(this->layers()), object_trafo * mv->get_matrix(), nullptr, &projected, vertical_points, [](){});
                    // Merge these projections with the output, layer by layer.
                    assert(! projected.empty());
                    assert(out.empty() || out.size() == projected.size());
                    if (out.empty())
                        out = std::move(projected);
                    else
                        for (size_t i = 0; i < out.size(); ++ i)
                            append(out[i], std::move(projected[i]));
                }
            }
        }
}

const Layer* PrintObject::get_layer_at_printz(coordf_t print_z) const {
    auto it = Slic3r::lower_bound_by_predicate(m_layers.begin(), m_layers.end(), [print_z](const Layer *layer) { return layer->print_z < print_z; });
    return (it == m_layers.end() || (*it)->print_z != print_z) ? nullptr : *it;
}



Layer* PrintObject::get_layer_at_printz(coordf_t print_z) { return const_cast<Layer*>(std::as_const(*this).get_layer_at_printz(print_z)); }



// Get a layer approximately at print_z.
const Layer* PrintObject::get_layer_at_printz(coordf_t print_z, coordf_t epsilon) const {
    coordf_t limit = print_z - epsilon;
    auto it = Slic3r::lower_bound_by_predicate(m_layers.begin(), m_layers.end(), [limit](const Layer *layer) { return layer->print_z < limit; });
    return (it == m_layers.end() || (*it)->print_z > print_z + epsilon) ? nullptr : *it;
}



Layer* PrintObject::get_layer_at_printz(coordf_t print_z, coordf_t epsilon) { return const_cast<Layer*>(std::as_const(*this).get_layer_at_printz(print_z, epsilon)); }

const Layer *PrintObject::get_first_layer_bellow_printz(coordf_t print_z, coordf_t epsilon) const
{
    coordf_t limit = print_z + epsilon;
    auto it = Slic3r::lower_bound_by_predicate(m_layers.begin(), m_layers.end(), [limit](const Layer *layer) { return layer->print_z < limit; });
    return (it == m_layers.begin()) ? nullptr : *(--it);
}
int PrintObject::get_layer_idx_get_printz(coordf_t print_z, coordf_t epsilon) {
    coordf_t limit = print_z + epsilon;
    auto     it    = Slic3r::lower_bound_by_predicate(m_layers.begin(), m_layers.end(), [limit](const Layer *layer) { return layer->print_z < limit; });
    return (it == m_layers.begin()) ? -1 : std::distance(m_layers.begin(), it);
}
// BBS
const Layer* PrintObject::get_layer_at_bottomz(coordf_t bottom_z, coordf_t epsilon) const {
    coordf_t limit_upper = bottom_z + epsilon;
    coordf_t limit_lower = bottom_z - epsilon;

    for (const Layer* layer : m_layers) {
        if (layer->bottom_z() > limit_lower)
            return layer->bottom_z() < limit_upper ? layer : nullptr;
    }

    return nullptr;
}

Layer* PrintObject::get_layer_at_bottomz(coordf_t bottom_z, coordf_t epsilon) { return const_cast<Layer*>(std::as_const(*this).get_layer_at_bottomz(bottom_z, epsilon)); }


} // namespace Slic3r
