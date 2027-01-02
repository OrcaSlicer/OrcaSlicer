#include "PerimeterGenerator.hpp"
#include "Algorithm/RegionExpansion.hpp"
#include "Arachne/utils/ExtrusionLine.hpp"
#include "Arachne/utils/ExtrusionJunction.hpp"
#include "BridgeDetector.hpp"
#include "ClipperUtils.hpp"
#include "ClipperZUtils.hpp"
#include "ExPolygon.hpp"
#include "ExtrusionEntity.hpp"
#include "ExtrusionEntityCollection.hpp"
#include "Feature/FuzzySkin/FuzzySkin.hpp"
#include "Polygon.hpp"
#include "Polyline.hpp"
#include "Point.hpp"
#include "Flow.hpp"
#include "PrintConfig.hpp"
#include "ShortestPath.hpp"
#include "Surface.hpp"
#include "TangoWalls.hpp"
#include "VariableWidth.hpp"
#include "Arachne/WallToolPaths.hpp"
#include "Geometry/ConvexHull.hpp"
#include "ExPolygonCollection.hpp"
#include "Geometry.hpp"
#include "Line.hpp"
#include <algorithm>
#include <cmath>
#include <cassert>
#include <cstddef>
#include <limits>
#include <iterator>
#include <map>
#include <memory>
#include <unordered_map>
#include <tuple>
#include <unordered_set>
#include <thread>
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>
#include <vector>
#include "libslic3r.h"
#include <utility>
#include "libslic3r/AABBTreeLines.hpp"
#include "BoundingBox.hpp"
#include "MultiMaterialSegmentation.hpp"
#include "SurfaceCollection.hpp"
static const int overhang_sampling_number = 6;
static const double narrow_loop_length_threshold = 10;
//BBS: when the width of expolygon is smaller than
//ext_perimeter_width + ext_perimeter_spacing  * (1 - SMALLER_EXT_INSET_OVERLAP_TOLERANCE),
//we think it's small detail area and will generate smaller line width for it
static constexpr double SMALLER_EXT_INSET_OVERLAP_TOLERANCE = 0.22;

namespace Slic3r {
    
using namespace Slic3r::Feature::FuzzySkin;

// Hierarchy of perimeters.
class PerimeterGeneratorLoop {
public:
    // Polygon of this contour.
    Polygon                             polygon;
    // Is it a contour or a hole?
    bool                                is_contour;
    // BBS: is perimeter using smaller width
    bool is_smaller_width_perimeter;
    // Depth in the hierarchy. External perimeter has depth = 0. An external perimeter could be both a contour and a hole.
    unsigned short                      depth;
    // ORCA: an external hole perimeter touching the next outer wall all around, with nothing between them.
    // E.g. a 1mm tube wall with 0.5mm walls: 2 lines, the contour's outer wall and the hole's.
    bool                                is_thin_wall_hole = false;
    // ORCA: an external hole perimeter with no room for an inner wall beside it, at most gap fill. Every thin wall
    // hole is one, and so is e.g. a 1.5mm tube wall with 0.5mm walls: 3 lines, the two outer walls and gap fill
    // between them. A 2mm tube wall has room for an inner wall a side and is not. Only set for Inner/Outer/Inner.
    bool                                is_narrow_wall_hole = false;
    // Children contour, may be both CCW and CW oriented (outer contours or holes).
    std::vector<PerimeterGeneratorLoop> children;

    PerimeterGeneratorLoop(const Polygon &polygon, unsigned short depth, bool is_contour, bool is_small_width_perimeter = false) :
        polygon(polygon), is_contour(is_contour), is_smaller_width_perimeter(is_small_width_perimeter), depth(depth) {}
    // External perimeter. It may be CCW or CW oriented (outer contour or hole contour).
    bool is_external() const { return this->depth == 0; }
    // An island, which may have holes, but it does not have another internal island.
    bool is_internal_contour() const;
};

using PerimeterGeneratorLoops = std::vector<PerimeterGeneratorLoop>;

template<class _T>
static bool detect_steep_overhang(const PrintRegionConfig *config,
                                  bool                     is_contour,
                                  const BoundingBox       &extrusion_bboxs,
                                  double                   extrusion_width,
                                  const _T                 extrusion,
                                  const ExPolygons        *lower_slices,
                                  bool                    &steep_overhang_contour,
                                  bool                    &steep_overhang_hole)
{
    double threshold = config->overhang_reverse_threshold.get_abs_value(extrusion_width);
    // Special case: reverse on every even (from GUI POV) layer
    if (threshold < EPSILON) {
        if (is_contour) {
            steep_overhang_contour = true;
        } else {
            steep_overhang_hole = true;
        }

        return true;
    }

    Polygons lower_slcier_chopped = ClipperUtils::clip_clipper_polygons_with_subject_bbox(*lower_slices, extrusion_bboxs, true);

    // All we need to check is whether we have lines outside `threshold`
    double off = threshold - 0.5 * extrusion_width;

    auto limiton_polygons = offset(lower_slcier_chopped, float(scale_(off)));

    auto remain_polylines = diff_pl(extrusion, limiton_polygons);
    if (!remain_polylines.empty()) {
        if (is_contour) {
            steep_overhang_contour = true;
        } else {
            steep_overhang_hole = true;
        }

        return true;
    }

    return false;
}

static ExtrusionEntityCollection traverse_loops(const PerimeterGenerator &perimeter_generator, const PerimeterGeneratorLoops &loops, ThickPolylines &thin_walls,
    bool &steep_overhang_contour, bool &steep_overhang_hole)
{
    // loops is an arrayref of ::Loop objects
    // turn each one into an ExtrusionLoop object
    ExtrusionEntityCollection   coll;
    
    // Detect steep overhangs
    bool overhangs_reverse = perimeter_generator.config->overhang_reverse &&
                             perimeter_generator.layer_id % 2 == 1; // Only calculate overhang degree on even (from GUI POV) layers

    for (const PerimeterGeneratorLoop &loop : loops) {
        bool is_external = loop.is_external();
        bool is_small_width = loop.is_smaller_width_perimeter;

        ExtrusionRole role;
        ExtrusionLoopRole loop_role;
        role = is_external ? erExternalPerimeter : erPerimeter;
        if (loop.is_internal_contour()) {
            // Note that we set loop role to ContourInternalPerimeter
            // also when loop is both internal and external (i.e.
            // there's only one contour loop).
            loop_role = elrInternal;
        } else {
            loop_role = loop.is_contour? elrDefault : elrHole;
        }

        // BBS: get lower polygons series, width, mm3_per_mm
        const std::vector<Polygons> *lower_polygons_series;
        double extrusion_mm3_per_mm;
        double extrusion_width;
        if (is_external) {
            if (is_small_width) {
                //BBS: smaller width external perimeter
                lower_polygons_series = &perimeter_generator.m_smaller_external_lower_polygons_series;
                extrusion_mm3_per_mm = perimeter_generator.smaller_width_ext_mm3_per_mm();
                extrusion_width = perimeter_generator.smaller_ext_perimeter_flow.width();
            } else {
                //BBS: normal external perimeter
                lower_polygons_series = &perimeter_generator.m_external_lower_polygons_series;
                extrusion_mm3_per_mm = perimeter_generator.ext_mm3_per_mm();
                extrusion_width = perimeter_generator.ext_perimeter_flow.width();
            }
        } else {
            //BBS: normal perimeter
            lower_polygons_series = &perimeter_generator.m_lower_polygons_series;
            extrusion_mm3_per_mm = perimeter_generator.mm3_per_mm();
            extrusion_width = perimeter_generator.perimeter_flow.width();
        }

        // Apply fuzzy skin if it is enabled for at least some part of the polygon.
        const Polygon polygon = apply_fuzzy_skin(loop.polygon, perimeter_generator, loop.depth, loop.is_contour);

        ExtrusionPaths paths;
        if (perimeter_generator.config->detect_overhang_wall && perimeter_generator.layer_id > perimeter_generator.object_config->raft_layers) {
            // detect overhanging/bridging perimeters

            // get non 100% overhang paths by intersecting this loop with the grown lower slices
            // prepare grown lower layer slices for overhang detection
            BoundingBox bbox(polygon.points);
            bbox.offset(SCALED_EPSILON);

            // Always reverse extrusion if use fuzzy skin: https://github.com/OrcaSlicer/OrcaSlicer/pull/2413#issuecomment-1769735357
            if (overhangs_reverse && perimeter_generator.has_fuzzy_skin) {
                if (loop.is_contour) {
                    steep_overhang_contour = true;
                } else if (perimeter_generator.has_fuzzy_hole) {
                    steep_overhang_hole = true;
                }
            }
            // Detect steep overhang
            // Skip the check if we already found steep overhangs
            bool found_steep_overhang = (loop.is_contour && steep_overhang_contour) || (!loop.is_contour && steep_overhang_hole);
            if (overhangs_reverse && !found_steep_overhang) {
                detect_steep_overhang(perimeter_generator.config, loop.is_contour, bbox, extrusion_width, Polygons{polygon}, perimeter_generator.lower_slices,
                                      steep_overhang_contour, steep_overhang_hole);
            }

            Polylines remain_polines;

            Polygons lower_polygons_series_clipped = ClipperUtils::clip_clipper_polygons_with_subject_bbox(lower_polygons_series->back(), bbox);

            Polylines inside_polines = intersection_pl({polygon}, lower_polygons_series_clipped);


            remain_polines = diff_pl({polygon}, lower_polygons_series_clipped);

            if (!inside_polines.empty())
                extrusion_paths_append(
                    paths,
                    std::move(inside_polines),
                    role,
                    extrusion_mm3_per_mm,
                    extrusion_width,
                    (float)perimeter_generator.layer_height);
            
            // get 100% overhang paths by checking what parts of this loop fall
            // outside the grown lower slices (thus where the distance between
            // the loop centerline and original lower slices is >= half nozzle diameter
            if (remain_polines.size() != 0) {
                extrusion_paths_append(paths, std::move(remain_polines),
                                       erOverhangPerimeter, perimeter_generator.mm3_per_mm_overhang(),
                                       perimeter_generator.overhang_flow.width(),
                                       perimeter_generator.overhang_flow.height());
            }

            // Reapply the nearest point search for starting point.
            // We allow polyline reversal because Clipper may have randomly reversed polylines during clipping.
            if(paths.empty()) continue;
            Point start_pt = Point(paths.front().first_point().x(), paths.front().first_point().y());
            chain_and_reorder_extrusion_paths(paths, &start_pt);
        } else {
            if (overhangs_reverse && perimeter_generator.layer_id > perimeter_generator.object_config->raft_layers) {
                // Always reverse if detect overhang wall is not enabled
                steep_overhang_contour = true;
                steep_overhang_hole    = true;
            }

            ExtrusionPath path(role);
            //BBS.
            path.polyline = Polyline3(polygon.split_at_first_point());
            path.mm3_per_mm = extrusion_mm3_per_mm;
            path.width = extrusion_width;
            path.height     = (float)perimeter_generator.layer_height;
            paths.emplace_back(std::move(path));
        }

        ExtrusionLoop extrusion_loop(std::move(paths), loop_role);
        // ORCA: The centerline before fuzzy skin, for an external loop whose points it changed.
        if (is_external && polygon.points != loop.polygon.points)
            extrusion_loop.untextured = std::make_shared<const Polygon>(loop.polygon);
        coll.append(std::move(extrusion_loop));
    }

    // Append thin walls to the nearest-neighbor search (only for first iteration)
    if (! thin_walls.empty()) {
        // Orca: apply fuzzy skin to thin walls as well
        for (auto& thin_wall : thin_walls) {
            // First, we convert the ThickPolyline into Arachne::ExtrusionLine so we could reuse our existing fuzzy code
            Arachne::ExtrusionLine el(0, true);
            el.junctions.reserve(thin_wall.points.size());
            for (int i = 0; i < thin_wall.points.size(); i++) {
                el.junctions.emplace_back(thin_wall.points[i], thin_wall.width[i], 0);
            }

            // Then we fuzzy it
            apply_fuzzy_skin(&el, perimeter_generator, true, thin_wall.is_closed());

            // Then convert the result back to ThickPolyline
            thin_wall = Arachne::to_thick_polyline(el);
        }

        variable_width(thin_walls, erExternalPerimeter, perimeter_generator.ext_perimeter_flow, coll.entities);
        thin_walls.clear();
    }

    // Traverse children and build the final collection.
	Point zero_point(0, 0);
	std::vector<std::pair<size_t, bool>> chain = chain_extrusion_entities(coll.entities, &zero_point);
    ExtrusionEntityCollection out;
    for (const std::pair<size_t, bool> &idx : chain) {
		assert(coll.entities[idx.first] != nullptr);
        if (idx.first >= loops.size()) {
            // This is a thin wall.
			out.entities.reserve(out.entities.size() + 1);
            out.entities.emplace_back(coll.entities[idx.first]);
			coll.entities[idx.first] = nullptr;
            if (idx.second)
				out.entities.back()->reverse();
        } else {
            const PerimeterGeneratorLoop &loop = loops[idx.first];
            assert(thin_walls.empty());
            ExtrusionEntityCollection children = traverse_loops(perimeter_generator, loop.children, thin_walls, steep_overhang_contour, steep_overhang_hole);
            out.entities.reserve(out.entities.size() + children.entities.size() + 1);
            ExtrusionLoop *eloop = static_cast<ExtrusionLoop*>(coll.entities[idx.first]);
            coll.entities[idx.first] = nullptr;

            // Orca: holes run against the contour, except thin wall holes, which run with it.
            if ((perimeter_generator.config->wall_direction == WallDirection::CounterClockwise) == (loop.is_contour || loop.is_thin_wall_hole))
                eloop->make_counter_clockwise();
            else
                eloop->make_clockwise();

            eloop->inset_idx = loop.depth;
            if (loop.is_contour) {
                out.append(std::move(children.entities));
                out.entities.emplace_back(eloop);
            } else {
                out.entities.emplace_back(eloop);
                out.append(std::move(children.entities));
            }
        }
    }
    return out;
}

static ClipperZUtils::ZPaths clip_extrusion(const ClipperZUtils::ZPath& subject, const ClipperZUtils::ZPaths& clip, ClipType clipType)
{
    auto zfill = [](const ClipperZUtils::ZPoint& e1bot, const ClipperZUtils::ZPoint& e1top, const ClipperZUtils::ZPoint& e2bot,
        const ClipperZUtils::ZPoint& e2top, ClipperZUtils::ZPoint& pt) {
            ClipperZUtils::ZPoint start = e1bot;
            ClipperZUtils::ZPoint end = e1top;

            if (start.z() <= 0 && end.z() <= 0) {
                start = e2bot;
                end = e2top;
            }

            assert(start.z() >= 0 && end.z() >= 0);

            // Interpolate extrusion line width.
            double length_sqr = (end - start).cast<double>().squaredNorm();
            double dist_sqr = (pt - start).cast<double>().squaredNorm();
            double t = std::sqrt(dist_sqr / length_sqr);

            pt.z() = start.z() + coord_t((end.z() - start.z()) * t);
        };

    ClipperZUtils::ZPaths clipped_paths = ClipperZUtils::clip_zpaths(clipType, ClipperZUtils::ZPaths{ subject }, true, clip, zfill);

    // Clipped path could contain vertices from the clip with a Z coordinate equal to zero.
    // For those vertices, we must assign value based on the subject.
    // This happens only in sporadic cases.
    for (ClipperZUtils::ZPath& path : clipped_paths)
        for (ClipperZUtils::ZPoint& c_pt : path)
            if (c_pt.z() == 0) {
                // Now we must find the corresponding line on with this point is located and compute line width (Z coordinate).
                if (subject.size() <= 2)
                    continue;

                const Point pt(c_pt.x(), c_pt.y());
                Point       projected_pt_min;
                auto        it_min = subject.begin();
                auto        dist_sqr_min = std::numeric_limits<double>::max();
                Point       prev(subject.front().x(), subject.front().y());
                for (auto it = std::next(subject.begin()); it != subject.end(); ++it) {
                    Point curr(it->x(), it->y());
                    Point projected_pt = pt.projection_onto(Line(prev, curr));
                    if (double dist_sqr = (projected_pt - pt).cast<double>().squaredNorm(); dist_sqr < dist_sqr_min) {
                        dist_sqr_min = dist_sqr;
                        projected_pt_min = projected_pt;
                        it_min = std::prev(it);
                    }
                    prev = curr;
                }

                assert(dist_sqr_min <= SCALED_EPSILON);
                assert(std::next(it_min) != subject.end());

                const Point  pt_a(it_min->x(), it_min->y());
                const Point  pt_b(std::next(it_min)->x(), std::next(it_min)->y());
                const double line_len = (pt_b - pt_a).cast<double>().norm();
                const double dist = (projected_pt_min - pt_a).cast<double>().norm();
                c_pt.z() = coord_t(double(it_min->z()) + (dist / line_len) * double(std::next(it_min)->z() - it_min->z()));
            }

    assert([&clipped_paths = std::as_const(clipped_paths)]() -> bool {
        for (const ClipperZUtils::ZPath& path : clipped_paths)
            for (const ClipperZUtils::ZPoint& pt : path)
                if (pt.z() <= 0)
                    return false;
        return true;
    }());

    return clipped_paths;
}

// Whether clipping an open path returned it whole, possibly reversed.
static bool is_whole_path(const ClipperZUtils::ZPaths &clipped, const ClipperZUtils::ZPath &path)
{
    if (clipped.size() != 1 || clipped.front().size() != path.size())
        return false;
    const ClipperZUtils::ZPath &piece    = clipped.front();
    const auto                  same_xy = [](const ClipperZUtils::ZPoint &a, const ClipperZUtils::ZPoint &b) { return a.x() == b.x() && a.y() == b.y(); };
    return std::equal(path.begin(), path.end(), piece.begin(), same_xy) || std::equal(path.begin(), path.end(), piece.rbegin(), same_xy);
}

static double clipper_z_path_length(const ClipperZUtils::ZPath &path)
{
    double len = 0.;
    for (size_t i = 1; i < path.size(); ++ i)
        len += (Vec2d(double(path[i].x()), double(path[i].y())) - Vec2d(double(path[i - 1].x()), double(path[i - 1].y()))).norm();
    return len;
}

struct PerimeterGeneratorArachneExtrusion
{
    Arachne::ExtrusionLine* extrusion = nullptr;
    // Indicates if closed ExtrusionLine is a contour or a hole. Used it only when ExtrusionLine is a closed loop.
    bool is_contour = false;
};

static ExtrusionEntityCollection traverse_extrusions(const PerimeterGenerator& perimeter_generator, std::vector<PerimeterGeneratorArachneExtrusion>& pg_extrusions,
    bool &steep_overhang_contour, bool &steep_overhang_hole)
{
    // Detect steep overhangs
    bool overhangs_reverse = perimeter_generator.config->overhang_reverse &&
                             perimeter_generator.layer_id % 2 == 1;  // Only calculate overhang degree on even (from GUI POV) layers

    ExtrusionEntityCollection extrusion_coll;
    for (PerimeterGeneratorArachneExtrusion& pg_extrusion : pg_extrusions) {
        Arachne::ExtrusionLine* extrusion = pg_extrusion.extrusion;
        if (extrusion->empty())
            continue;

        const bool    is_external = extrusion->inset_idx == 0;
        ExtrusionRole role = is_external ? erExternalPerimeter : erPerimeter;

        const bool  is_contour = !extrusion->is_closed || pg_extrusion.is_contour;
        // ORCA: The centerline before fuzzy skin, for a closed external loop whose points it changes. Copied only where
        // the layer has fuzzy skin on this kind of loop.
        Polygon untextured;
        if (is_external && extrusion->is_closed &&
            (pg_extrusion.is_contour ? perimeter_generator.has_fuzzy_skin : perimeter_generator.has_fuzzy_hole))
            for (const Arachne::ExtrusionJunction &junction : extrusion->junctions)
                untextured.points.push_back(junction.p);
        apply_fuzzy_skin(extrusion, perimeter_generator, is_contour, extrusion->is_closed);
        const bool textured = !untextured.empty() &&
            !std::equal(untextured.points.begin(), untextured.points.end(), extrusion->junctions.begin(), extrusion->junctions.end(),
                        [](const Point &point, const Arachne::ExtrusionJunction &junction) { return point == junction.p; });

        ExtrusionPaths paths;
        // detect overhanging/bridging perimeters
        if (perimeter_generator.config->detect_overhang_wall && perimeter_generator.layer_id > perimeter_generator.object_config->raft_layers) {
            ClipperZUtils::ZPath extrusion_path;
            extrusion_path.reserve(extrusion->size());
            BoundingBox extrusion_path_bbox;
            for (const Arachne::ExtrusionJunction &ej : extrusion->junctions) {
                extrusion_path.emplace_back(ej.p.x(), ej.p.y(), ej.w);
                extrusion_path_bbox.merge(Point(ej.p.x(), ej.p.y()));
            }

            ClipperZUtils::ZPaths lower_slices_paths;
            {
                lower_slices_paths.reserve(perimeter_generator.lower_slices_polygons().size());
                Points clipped;
                extrusion_path_bbox.offset(SCALED_EPSILON);
                for (const Polygon &poly : perimeter_generator.lower_slices_polygons()) {
                    clipped.clear();
                    ClipperUtils::clip_clipper_polygon_with_subject_bbox(poly.points, extrusion_path_bbox, clipped);
                    if (!clipped.empty()) {
                        lower_slices_paths.emplace_back();
                        ClipperZUtils::ZPath &out = lower_slices_paths.back();
                        out.reserve(clipped.size());
                        for (const Point &pt : clipped)
                          out.emplace_back(pt.x(), pt.y(), 0);
                    }
                }
            }

            // get non-overhang paths by intersecting this loop with the grown lower slices
            const ClipperZUtils::ZPaths supported_paths = clip_extrusion(extrusion_path, lower_slices_paths, ctIntersection);
            extrusion_paths_append(paths, supported_paths, role,
                                   is_external ? perimeter_generator.ext_perimeter_flow : perimeter_generator.perimeter_flow);

            // Always reverse extrusion if use fuzzy skin: https://github.com/OrcaSlicer/OrcaSlicer/pull/2413#issuecomment-1769735357
            if (overhangs_reverse && perimeter_generator.has_fuzzy_skin) {
                if (pg_extrusion.is_contour) {
                    steep_overhang_contour = true;
                } else if (perimeter_generator.has_fuzzy_hole) {
                    steep_overhang_hole = true;
                }
            }
            // Detect steep overhang
            // Skip the check if we already found steep overhangs
            bool found_steep_overhang = (pg_extrusion.is_contour && steep_overhang_contour) || (!pg_extrusion.is_contour && steep_overhang_hole);
            if (overhangs_reverse && !found_steep_overhang) {
                std::map<double, ExtrusionPaths> recognization_paths;
                for (const ExtrusionPath &path : paths) {
                    if (recognization_paths.count(path.width))
                        recognization_paths[path.width].emplace_back(std::move(path));
                    else
                        recognization_paths.insert(std::pair<double, ExtrusionPaths>(path.width, {std::move(path)}));
                }
                for (const auto &it : recognization_paths) {
                    Polylines be_clipped;

                    for (const ExtrusionPath &p : it.second) {
                        be_clipped.emplace_back(p.polyline.to_polyline());
                    }

                    BoundingBox extrusion_bboxs = get_extents(be_clipped);

                    if (detect_steep_overhang(perimeter_generator.config, pg_extrusion.is_contour, extrusion_bboxs, it.first, be_clipped, perimeter_generator.lower_slices,
                        steep_overhang_contour, steep_overhang_hole)) {
                        break;
                    }
                }
            }

            // get overhang paths by checking what parts of this loop fall
            // outside the grown lower slices (thus where the distance between
            // the loop centerline and original lower slices is >= half nozzle diameter
            // Nothing is left outside when the whole loop is supported, which is the case for most of them.
            if (!is_whole_path(supported_paths, extrusion_path))
                extrusion_paths_append(paths, clip_extrusion(extrusion_path, lower_slices_paths, ctDifference), erOverhangPerimeter,
                    perimeter_generator.overhang_flow);

            // Reapply the nearest point search for starting point.
            // We allow polyline reversal because Clipper may have randomly reversed polylines during clipping.
            // Arachne sometimes creates extrusion with zero-length (just two same endpoints);
            if (!paths.empty()) {
                Point start_point = paths.front().first_point();
                if (!extrusion->is_closed) {
                    // Especially for open extrusion, we need to select a starting point that is at the start
                    // or the end of the extrusions to make one continuous line. Also, we prefer a non-overhang
                    // starting point.
                    struct PointInfo
                    {
                        size_t occurrence = 0;
                        bool   is_overhang = false;
                    };
                    std::unordered_map<Point, PointInfo, PointHash> point_occurrence;
                    for (const ExtrusionPath& path : paths) {
                        Point first_p = path.polyline.first_point().to_point();
                        Point last_p  = path.polyline.last_point().to_point();
                        ++point_occurrence[first_p].occurrence;
                        ++point_occurrence[last_p].occurrence;
                        if (path.role() == erOverhangPerimeter) {
                            point_occurrence[first_p].is_overhang = true;
                            point_occurrence[last_p].is_overhang = true;
                        }
                    }

                    // Prefer non-overhang point as a starting point.
                    for (const std::pair<Point, PointInfo> pt : point_occurrence)
                        if (pt.second.occurrence == 1) {
                            start_point = pt.first;
                            if (!pt.second.is_overhang) {
                                start_point = pt.first;
                                break;
                            }
                        }
                    // ORCA: Tango has already put the better end first.
                    if (perimeter_generator.object_config->wall_generator.value == PerimeterGeneratorType::Tango)
                        if (const auto it = point_occurrence.find(extrusion->junctions.front().p);
                            it != point_occurrence.end() && it->second.occurrence == 1 && ! it->second.is_overhang)
                            start_point = it->first;
                }

                chain_and_reorder_extrusion_paths(paths, &start_point);

                if (overhangs_reverse) {
                    for (const ExtrusionPath& path : paths) {
                        if (path.role() == erOverhangPerimeter) {
                            if (pg_extrusion.is_contour)
                                steep_overhang_contour = true;
                            else
                                steep_overhang_hole = true;
                            break;
                        }
                    }
                }
            }
        }
        else {
            if (overhangs_reverse && perimeter_generator.layer_id > perimeter_generator.object_config->raft_layers) {
                // Always reverse if detect overhang wall is not enabled
                steep_overhang_contour = true;
                steep_overhang_hole    = true;
            }

            extrusion_paths_append(paths, *extrusion, role, is_external ? perimeter_generator.ext_perimeter_flow : perimeter_generator.perimeter_flow);
        }

        // Append paths to collection.
        if (!paths.empty()) {
            if (extrusion->is_closed) {
                ExtrusionLoop extrusion_loop(std::move(paths), pg_extrusion.is_contour ? elrDefault : elrHole);
                extrusion_loop.inset_idx = extrusion->inset_idx;
                if (textured)
                    extrusion_loop.untextured = std::make_shared<const Polygon>(std::move(untextured));
                if ((perimeter_generator.config->wall_direction == WallDirection::CounterClockwise) ==
                    (pg_extrusion.is_contour || pg_extrusions.size() == 2))
                    extrusion_loop.make_counter_clockwise();
                else
                    extrusion_loop.make_clockwise();  
                // TODO: it seems in practice that ExtrusionLoops occasionally have significantly disconnected paths,
                // triggering the asserts below. Is this a problem?
                for (auto it = std::next(extrusion_loop.paths.begin()); it != extrusion_loop.paths.end(); ++it) {
                    assert(it->polyline.points.size() >= 2);
                    assert(std::prev(it)->polyline.last_point() == it->polyline.first_point());
                }
                assert(extrusion_loop.paths.front().first_point() == extrusion_loop.paths.back().last_point());
                extrusion_coll.append(std::move(extrusion_loop));
                // Orca: Reverse the order of paths for thin wall holes. We define thin wall hole as a hole with only one perimeter.
                const bool thin_wall_hole = !pg_extrusion.is_contour && pg_extrusions.size() == 2;
                if (thin_wall_hole && perimeter_generator.config->wall_sequence != WallSequence::OuterInner &&
                    !perimeter_generator.outer_walls_first_for_brim())
                    std::reverse(extrusion_coll.entities.begin(), extrusion_coll.entities.end());
            }
            else {
                // Because we are processing one ExtrusionLine all ExtrusionPaths should form one connected path.
                // But there is possibility that due to numerical issue there is poss
                // TODO: do we need some tolerance for disconnected paths below?
                for (auto it = std::next(paths.begin()); it != paths.end(); ++it) {
                    assert(it->polyline.points.size() >= 2);
                    assert(std::prev(it)->polyline.last_point() == it->polyline.first_point());
                }
                ExtrusionMultiPath multi_path;
                multi_path.inset_idx = extrusion->inset_idx;
                multi_path.paths.emplace_back(std::move(paths.front()));

                for (auto it_path = std::next(paths.begin()); it_path != paths.end(); ++it_path) {
                    if (multi_path.paths.back().last_point() != it_path->first_point()) {
                        extrusion_coll.append(ExtrusionMultiPath(std::move(multi_path)));
                        multi_path.paths.clear();
                    }
                    multi_path.paths.emplace_back(std::move(*it_path));
                }

                extrusion_coll.append(ExtrusionMultiPath(std::move(multi_path)));
            }
        }
    }

    return extrusion_coll;
}

// ORCA: only_one_wall_top acts on top surfaces, so without a top shell there is nothing for it to act on: zero top
// shell layers retype the top surfaces as internal, see LayerRegion::prepare_fill_surfaces(). A 0% top surface
// density does leave a top surface - just an unfilled one - so it does not disable the feature.
// ConfigManipulation::toggle_print_fff_options() hides the option under the same condition, so a profile that left
// it enabled does not act behind a hidden checkbox.
static bool has_top_shell_layers(const PrintRegionConfig &config)
{
    return config.top_shell_layers.value > 0;
}

// ORCA: only_one_wall_first_layer thins the first layer to a single wall, the bottom counterpart of the above and
// gated the same way: zero bottom shell layers retype the bottom surfaces as internal, so that wall would ring
// sparse infill on the bed. The bottom surface density plays no part - an unfilled bottom surface is still a bottom
// surface, exactly as for the top - and it cannot reach zero anyway, being capped at a 10% minimum.
// only_one_wall_bottom is gated the same way.
static bool has_bottom_shell_layers(const PrintRegionConfig &config)
{
    return config.bottom_shell_layers.value > 0;
}

// ORCA: the inner walls are only given up when a top fill takes their space, and it has to actually reach it -
// a 0% top surface density leaves no fill at all, and without top_surface_expansion the fill never grows over
// them. Either way the original generation is kept (re-onion the not-top region), which is what users of
// only_one_wall_top alone have always got.
static bool top_fill_replaces_inner_walls(const PrintRegionConfig &config)
{
    return has_top_shell_layers(config) && config.top_surface_density.value > 0 && config.top_surface_expansion.value > 0;
}

// ORCA: only_one_wall_top - how much of a wall runs over the top surface, measured along its centerline. The
// vertices alone do not tell: a wall can cross the top between two vertices that both sit next to a feature
// that keeps rising, which is what a long straight wall along a wide ledge looks like.
static double over_top_length(const Polyline &centerline, const ExPolygons &top_region, const BoundingBox &top_region_bbox)
{
    if (! get_extents(centerline).overlap(top_region_bbox))
        return 0.;
    return total_length(intersection_pl(Polylines{ centerline }, top_region));
}

// ORCA: the area the top fill takes, the top fills grown by half the outer wall spacing to meet the outer wall.
static ExPolygons top_fill_area(const ExPolygons &top_fills, const ExPolygons &fill_clip, coord_t ext_perimeter_spacing)
{
    return intersection_ex(fill_clip, offset_ex(top_fills, double(ext_perimeter_spacing / 2)));
}

// ORCA: only_one_wall_top for Arachne - cut out of the already generated inner walls the parts running over the top
// surface, so geometry that continues upward keeps its walls. A wall too short over the top to be worth slitting open
// is left whole, its footprint reported in kept_over_top for the caller to withhold from the top fill.
static void clip_inner_walls_over_top(std::vector<Arachne::VariableWidthLines> &inner_perimeters, const ExPolygons &top_region, coord_t perimeter_width, Polygons &kept_over_top)
{
    const BoundingBox top_region_bbox = get_extents(top_region).inflated(SCALED_EPSILON);
    auto centerline_of = [](const Arachne::ExtrusionLine &el) {
        Polyline centerline;
        centerline.points.reserve(el.junctions.size());
        for (const Arachne::ExtrusionJunction &j : el.junctions)
            centerline.points.emplace_back(j.p);
        return centerline;
    };
    auto covered_by = [&centerline_of](const Arachne::ExtrusionLine &el) {
        coord_t width = 0;
        for (const Arachne::ExtrusionJunction &j : el.junctions)
            width = std::max(width, j.w);
        return offset(centerline_of(el), float(width) / 2.f);
    };
    // Pull the cut back by half a wall width: the clip severs the centerline, but the bead's rounded end
    // extends half a width past its endpoint and would otherwise overlap the top fill.
    ClipperZUtils::ZPaths top_paths_z;
    for (const Polygon &poly : to_polygons(offset_ex(top_region, float(perimeter_width) / 2.f))) {
        top_paths_z.emplace_back();
        ClipperZUtils::ZPath &out = top_paths_z.back();
        out.reserve(poly.points.size());
        for (const Point &pt : poly.points)
            out.emplace_back(pt.x(), pt.y(), 0);
    }
    for (Arachne::VariableWidthLines &inner_perimeter : inner_perimeters) {
        Arachne::VariableWidthLines kept;
        kept.reserve(inner_perimeter.size());
        for (Arachne::ExtrusionLine &el : inner_perimeter) {
            if (el.empty())
                continue;
            const Polyline centerline = centerline_of(el);
            const double   over       = over_top_length(centerline, top_region, top_region_bbox);
            if (over <= 0.) {
                kept.emplace_back(std::move(el));
                continue;
            }
            ClipperZUtils::ZPath subject;
            subject.reserve(el.size());
            for (const Arachne::ExtrusionJunction &j : el.junctions)
                subject.emplace_back(j.p.x(), j.p.y(), j.w);
            if (over >= clipper_z_path_length(subject) - double(SCALED_EPSILON))
                continue; // the clip below would return nothing anyway
            ClipperZUtils::ZPaths pieces = clip_extrusion(subject, top_paths_z, ctDifference);

            // Clipper treats the subject as an open polyline, so it also cuts a closed loop at its (arbitrary)
            // start vertex and may reverse pieces. Stitch pieces sharing an endpoint back together.
            auto same_pt = [](const ClipperZUtils::ZPoint &p, const ClipperZUtils::ZPoint &q) {
                return std::abs(p.x() - q.x()) <= SCALED_EPSILON && std::abs(p.y() - q.y()) <= SCALED_EPSILON;
            };
            for (size_t i = 0; i < pieces.size(); ++ i) {
                for (size_t j = i + 1; j < pieces.size();) {
                    ClipperZUtils::ZPath &a = pieces[i];
                    ClipperZUtils::ZPath &b = pieces[j];
                    if (same_pt(a.front(), b.front()) || same_pt(a.front(), b.back()))
                        std::reverse(a.begin(), a.end());
                    if (same_pt(a.back(), b.back()))
                        std::reverse(b.begin(), b.end());
                    if (same_pt(a.back(), b.front())) {
                        a.insert(a.end(), b.begin() + 1, b.end());
                        pieces.erase(pieces.begin() + j);
                        j = i + 1; // the merged path has new endpoints, restart the scan
                    } else
                        ++ j;
                }
            }

            // If the clip removed next to nothing, keep the loop untouched instead of slitting it open. The
            // half-width pull-back above already costs about one width per crossing, hence two widths.
            double kept_length = 0.;
            for (const ClipperZUtils::ZPath &path : pieces)
                kept_length += clipper_z_path_length(path);
            if (clipper_z_path_length(subject) - kept_length < 2. * double(perimeter_width)) {
                append(kept_over_top, covered_by(el));
                kept.emplace_back(std::move(el));
                continue;
            }

            for (const ClipperZUtils::ZPath &path : pieces) {
                Arachne::ExtrusionLine clipped(el.inset_idx, el.is_odd);
                clipped.junctions.reserve(path.size());
                for (const ClipperZUtils::ZPoint &pt : path)
                    clipped.junctions.emplace_back(Point(pt.x(), pt.y()), coord_t(pt.z()), el.inset_idx);
                // Discard tiny leftovers that would print as zits.
                if (clipped.size() >= 2 && clipped.getLength() >= perimeter_width)
                    kept.emplace_back(std::move(clipped));
            }
        }
        inner_perimeter = std::move(kept);
    }
}

// ORCA: only_one_wall_top - widest bead of the given walls.
static coord_t widest_bead(const std::vector<Arachne::VariableWidthLines> &walls)
{
    coord_t widest = 0;
    for (const Arachne::VariableWidthLines &group : walls)
        for (const Arachne::ExtrusionLine &el : group)
            for (const Arachne::ExtrusionJunction &j : el.junctions)
                widest = std::max(widest, j.w);
    return widest;
}

// ORCA: only_one_wall_top - length of the walls running further than tolerance from the reference walls, outside the
// excluded area.
static double length_off_reference(const std::vector<Arachne::VariableWidthLines> &walls, const Arachne::VariableWidthLines &reference,
                                   const ExPolygons &excluded, coord_t tolerance)
{
    auto append_centerlines = [](const Arachne::VariableWidthLines &lines, Polylines &out) {
        for (const Arachne::ExtrusionLine &el : lines) {
            if (el.junctions.size() < 2)
                continue;
            Polyline &centerline = out.emplace_back();
            centerline.points.reserve(el.junctions.size());
            for (const Arachne::ExtrusionJunction &j : el.junctions)
                centerline.points.emplace_back(j.p);
        }
    };
    Polylines wall_centerlines;
    Polylines reference_centerlines;
    for (const Arachne::VariableWidthLines &group : walls)
        append_centerlines(group, wall_centerlines);
    append_centerlines(reference, reference_centerlines);

    Polylines off_reference = diff_pl(wall_centerlines, offset(reference_centerlines, float(tolerance)));
    if (! excluded.empty())
        off_reference = diff_pl(off_reference, excluded);
    return total_length(off_reference);
}

// ORCA: only_one_wall_top - area covered by the given walls at their local widths.
static Polygons walls_footprint(const Arachne::VariableWidthLines &walls)
{
    Polygons footprint;
    for (const Arachne::ExtrusionLine &el : walls)
        for (size_t i = 1; i < el.junctions.size(); ++ i) {
            const Arachne::ExtrusionJunction &a     = el.junctions[i - 1];
            const Arachne::ExtrusionJunction &b     = el.junctions[i];
            const coord_t                     width = std::max(a.w, b.w);
            if (width > 0)
                append(footprint, offset(Polyline(a.p, b.p), float(width) / 2.f));
        }
    return union_(footprint);
}

// ORCA: tango_short_inner_walls - takes out the inner walls shorter than a length, except around holes and on top and bottom
// surfaces. Infill behind them takes their place.
static void remove_short_inner_walls(std::vector<Arachne::VariableWidthLines> &perimeters, ExPolygons &infill_contour, double min_length,
                                     coord_t spacing, const ExPolygons &lower_slices, const ExPolygons &upper_slices)
{
    std::vector<Arachne::ExtrusionLine *> candidates;
    BoundingBox                           bbox;
    for (Arachne::VariableWidthLines &walls : perimeters)
        for (Arachne::ExtrusionLine &wall : walls)
            if (wall.inset_idx > 0 && ! wall.empty() && wall.getLength() < min_length && (! wall.is_closed || wall.is_contour())) {
                candidates.emplace_back(&wall);
                for (const Arachne::ExtrusionJunction &junction : wall.junctions)
                    bbox.merge(junction.p);
            }
    if (candidates.empty())
        return;

    bbox.offset(2 * spacing);
    const Polygons lower = ClipperUtils::clip_clipper_polygons_with_subject_bbox(lower_slices, bbox);
    const Polygons upper = ClipperUtils::clip_clipper_polygons_with_subject_bbox(upper_slices, bbox);
    Polygons       freed;
    for (Arachne::ExtrusionLine *wall : candidates) {
        // With round joints, so that the area for infill gets smooth edges.
        Polygons footprint;
        for (size_t i = 1; i < wall->size(); ++i)
            append(footprint, offset(Polyline(wall->junctions[i - 1].p, wall->junctions[i].p), 0.5f * float(wall->junctions[i].w), jtRound, scaled<double>(0.01), etOpenRound));
        const auto exposed   = [&footprint, spacing](const Polygons &slices) { return ! opening_ex(diff_ex(footprint, slices), 0.1f * float(spacing)).empty(); };
        if (exposed(lower) || exposed(upper))
            continue;
        append(freed, std::move(footprint));
        wall->clear();
    }
    if (freed.empty())
        return;
    for (Arachne::VariableWidthLines &walls : perimeters)
        walls.erase(std::remove_if(walls.begin(), walls.end(), [](const Arachne::ExtrusionLine &wall) { return wall.empty(); }), walls.end());

    // A space narrower than a line gets no infill.
    const ExPolygons infill = opening_ex(infill_contour, 0.5f * float(spacing));
    if (infill.empty())
        return;
    append(freed, to_polygons(infill_contour));
    ExPolygons areas = closing_ex(freed, 0.1f * float(spacing));
    areas.erase(std::remove_if(areas.begin(), areas.end(), [&infill](const ExPolygon &area) { return intersection_ex(ExPolygons{ area }, infill).empty(); }), areas.end());
    append(infill_contour, std::move(areas));
    infill_contour = union_ex(infill_contour);
}

// ORCA: the classic generator's one wall threshold.
double PerimeterGenerator::one_wall_min_width() const
{
    return std::max(double(this->ext_perimeter_flow.scaled_spacing() / 2. + 10),
                    scale_(config->min_width_top_surface.get_abs_value(unscale_(this->perimeter_flow.scaled_width()))));
}

void PerimeterGenerator::split_top_surfaces(const ExPolygons &orig_polygons, ExPolygons &top_fills,
                                            ExPolygons &non_top_polygons, ExPolygons &fill_clip) const {
    // other perimeters
    coord_t perimeter_width = this->perimeter_flow.scaled_width();
    coord_t perimeter_spacing = this->perimeter_flow.scaled_spacing();

    // external perimeters
    coord_t ext_perimeter_spacing = this->ext_perimeter_flow.scaled_spacing();

    // don't takes into account too thin areas
    // get boungding box of last
    BoundingBox last_box = get_extents(orig_polygons);
    last_box.offset(SCALED_EPSILON);

    // skip if the exposed area is smaller than "min_width_top_surface"
    const double min_width_top_surface = this->one_wall_min_width();

    // get the Polygons upper the polygon this layer
    const ExPolygons  upper_same_region = object_config->interface_shells ? to_expolygons(this->upper_slices_same_region->surfaces) : ExPolygons();
    const ExPolygons &upper             = object_config->interface_shells ? upper_same_region : *this->upper_slices;

    // get the real top surface
    ExPolygons bridge_checker;
    auto nozzle_diameter = this->print_config->nozzle_diameter.get_at(this->config->outer_wall_filament_id - 1);
    // Check whether surface be bridge or not
    if (this->lower_slices != NULL) {
        // BBS: get the Polygons below the polygon this layer
        Polygons lower_polygons_series_clipped =
            ClipperUtils::clip_clipper_polygons_with_subject_bbox(*this->lower_slices, last_box);
        double bridge_offset = std::max(double(ext_perimeter_spacing), (double(perimeter_width)));
        // SoftFever: improve bridging
        const float bridge_margin =
            std::min(float(scale_(BRIDGE_INFILL_MARGIN)), float(scale_(nozzle_diameter * BRIDGE_INFILL_MARGIN / 0.4)));
        bridge_checker = offset_ex(diff_ex(orig_polygons, lower_polygons_series_clipped, ApplySafetyOffset::Yes),
                                   1.5 * bridge_offset + bridge_margin + perimeter_spacing / 2.);
    }
    ExPolygons delete_bridge = diff_ex(orig_polygons, bridge_checker, ApplySafetyOffset::Yes);

    auto uncovered_by = [&](const ExPolygons &covering) {
        return diff_ex(delete_bridge, offset(ClipperUtils::clip_clipper_polygons_with_subject_bbox(covering, last_box), float(min_width_top_surface)),
                       ApplySafetyOffset::Yes);
    };
    ExPolygons top_polygons = uncovered_by(upper);
    // ORCA: no walls are rerouted round features too narrow for two walls a side, such as lettering, see docs/HLSD/only-one-wall-top.md.
    if (! top_polygons.empty() && ! top_fill_replaces_inner_walls(*this->config)) {
        ExPolygons wide_upper;
        bool       has_narrow = false;
        for (const ExPolygon &ex : upper)
            if (const BoundingBox bbox = get_extents(ex); last_box.overlap(bbox)) {
                if (last_box.contains(bbox) && offset_ex(ex, -float(ext_perimeter_spacing + perimeter_spacing)).empty())
                    has_narrow = true;
                else
                    wide_upper.emplace_back(ex);
            }
        if (has_narrow)
            top_polygons = uncovered_by(wide_upper);
    }

    this->split_exposed_surfaces(orig_polygons, top_polygons, top_fills, &non_top_polygons, fill_clip);
}

// ORCA: bridges count as bottom surfaces, unlike top ones.
void PerimeterGenerator::split_bottom_surfaces(const ExPolygons &orig_polygons, ExPolygons &bottom_fills, ExPolygons &fill_clip) const
{
    const BoundingBox orig_box = get_extents(orig_polygons).inflated(SCALED_EPSILON);
    const Polygons    lower    = offset(ClipperUtils::clip_clipper_polygons_with_subject_bbox(*this->lower_slices, orig_box),
                                        float(this->one_wall_min_width()));
    this->split_exposed_surfaces(orig_polygons, diff_ex(orig_polygons, lower, ApplySafetyOffset::Yes), bottom_fills, nullptr, fill_clip);
}

// ORCA: grows the thresholded top or bottom surface into the area its fill takes.
void PerimeterGenerator::split_exposed_surfaces(const ExPolygons &orig_polygons, const ExPolygons &exposed, ExPolygons &fills,
                                                ExPolygons *non_exposed_polygons, ExPolygons &fill_clip) const
{
    // other perimeters
    coord_t perimeter_spacing = this->perimeter_flow.scaled_spacing();

    // external perimeters
    coord_t ext_perimeter_width = this->ext_perimeter_flow.scaled_width();
    coord_t ext_perimeter_spacing = this->ext_perimeter_flow.scaled_spacing();

    bool has_gap_fill = this->config->gap_infill_speed.get_at(get_extruder_index(*print_config, this->config->outer_wall_filament_id - 1)) > 0;

    // split the polygons with top/not_top
    // get the offset from solid surface anchor
    coord_t offset_top_surface =
        scale_(0.9 * (config->wall_loops.value == 0
                          ? 0.
                          : unscaled(double(ext_perimeter_width +
                                            perimeter_spacing * int(int(config->wall_loops.value) - int(1))))));
    // if possible, try to not push the extra perimeters inside the sparse infill
    if (offset_top_surface >
        0.9 * (config->wall_loops.value <= 1 ? 0. : (perimeter_spacing * (config->wall_loops.value - 1))))
        offset_top_surface -=
            coord_t(0.9 * (config->wall_loops.value <= 1 ? 0. : (perimeter_spacing * (config->wall_loops.value - 1))));
    else
        offset_top_surface = 0;

    // set the clip to a virtual "second perimeter"
    fill_clip = offset_ex(orig_polygons, -double(ext_perimeter_spacing));

    // get the not-top surface, from the "real top" but enlarged by external_infill_margin (and the
    // min_width_top_surface we removed a bit before)
    ExPolygons temp_gap;
    if (non_exposed_polygons != nullptr && has_gap_fill)
        temp_gap = diff_ex(exposed, fill_clip);
    ExPolygons inner_polygons =
        diff_ex(orig_polygons,
                offset_ex(exposed, offset_top_surface + this->one_wall_min_width() - double(ext_perimeter_spacing / 2.)),
                ApplySafetyOffset::Yes);
    // get the enlarged top surface, by using inner_polygons instead of upper_slices, and clip it for it to be exactly
    // the polygons to fill.
    // increase by half peri the inner space to fill the frontier between last and stored.
    fills = union_ex(fills, diff_ex(fill_clip, inner_polygons, ApplySafetyOffset::Yes));
    //set the clip to the external wall but go back inside by infill_extrusion_width/2 to be sure the extrusion won't go outside even with a 100% overlap.
    auto   nozzle_diameter         = this->print_config->nozzle_diameter.get_at(this->config->outer_wall_filament_id - 1);
    double infill_spacing_unscaled = this->config->sparse_infill_line_width.get_abs_value(nozzle_diameter);
    if (infill_spacing_unscaled == 0) infill_spacing_unscaled = Flow::auto_extrusion_width(frInfill, nozzle_diameter);
    fill_clip = offset_ex(orig_polygons, double(ext_perimeter_spacing / 2.) - scale_(infill_spacing_unscaled / 2.));

    if (non_exposed_polygons != nullptr) {
        // Assigned last, as it may alias orig_polygons.
        ExPolygons non_exposed = intersection_ex(inner_polygons, orig_polygons);
        if (has_gap_fill)
            non_exposed = union_ex(non_exposed, temp_gap);
        *non_exposed_polygons = std::move(non_exposed);
    }
}

// Port "extra perimeters on overhangs" from PrusaSlicer. Original author: PavelMikus pavel.mikus.mail@seznam.cz
// Based on: https://github.com/prusa3d/PrusaSlicer/blob/c05542590d7c2d73eb69bbf7a82a482a075815c1/src/libslic3r/PerimeterGenerator.cpp#L667-L1071
// find out if paths touch - at least one point of one path is within limit distance of second path
bool paths_touch(const ExtrusionPath &path_one, const ExtrusionPath &path_two, double limit_distance)
{
    AABBTreeLines::LinesDistancer<Line> lines_two{path_two.as_polyline().lines()};
    for (size_t pt_idx = 0; pt_idx < path_one.polyline.size(); pt_idx++) {
        Point pt = path_one.polyline.points[pt_idx].to_point();
        if (lines_two.distance_from_lines<false>(pt) < limit_distance) {
            return true;
        }
    }
    AABBTreeLines::LinesDistancer<Line> lines_one{path_one.as_polyline().lines()};
    for (size_t pt_idx = 0; pt_idx < path_two.polyline.size(); pt_idx++) {
        Point pt = path_two.polyline.points[pt_idx].to_point();
        if (lines_one.distance_from_lines<false>(pt) < limit_distance) {
            return true;
        }
    }
    return false;
}

Polylines reconnect_polylines(const Polylines &polylines, double limit_distance)
{
    if (polylines.empty())
        return polylines;

    std::unordered_map<size_t, Polyline> connected;
    connected.reserve(polylines.size());
    for (size_t i = 0; i < polylines.size(); i++) {
        if (!polylines[i].empty()) {
            connected.emplace(i, polylines[i]);
        }
    }

    for (size_t a = 0; a < polylines.size(); a++) {
        if (connected.find(a) == connected.end()) {
            continue;
        }
        Polyline &base = connected.at(a);
        for (size_t b = a + 1; b < polylines.size(); b++) {
            if (connected.find(b) == connected.end()) {
                continue;
            }
            Polyline &next = connected.at(b);
            if ((base.last_point() - next.first_point()).cast<double>().squaredNorm() < limit_distance * limit_distance) {
                base.append(std::move(next));
                connected.erase(b);
            } else if ((base.last_point() - next.last_point()).cast<double>().squaredNorm() < limit_distance * limit_distance) {
                base.points.insert(base.points.end(), next.points.rbegin(), next.points.rend());
                connected.erase(b);
            } else if ((base.first_point() - next.last_point()).cast<double>().squaredNorm() < limit_distance * limit_distance) {
                next.append(std::move(base));
                base = std::move(next);
                base.reverse();
                connected.erase(b);
            } else if ((base.first_point() - next.first_point()).cast<double>().squaredNorm() < limit_distance * limit_distance) {
                base.reverse();
                base.append(std::move(next));
                base.reverse();
                connected.erase(b);
            }
        }
    }

    Polylines result;
    for (auto &ext : connected) {
        result.push_back(std::move(ext.second));
    }

    return result;
}

ExtrusionPaths sort_extra_perimeters(const ExtrusionPaths& extra_perims, int index_of_first_unanchored, double extrusion_spacing)
{
    if (extra_perims.empty()) return {};

    std::vector<std::unordered_set<size_t>> dependencies(extra_perims.size());
    for (size_t path_idx = 0; path_idx < extra_perims.size(); path_idx++) {
        for (size_t prev_path_idx = 0; prev_path_idx < path_idx; prev_path_idx++) {
            if (paths_touch(extra_perims[path_idx], extra_perims[prev_path_idx], extrusion_spacing * 1.5f)) {
                       dependencies[path_idx].insert(prev_path_idx);        
            }
        }
    }

    std::vector<bool> processed(extra_perims.size(), false);
    for (int path_idx = 0; path_idx < index_of_first_unanchored; path_idx++) {
        processed[path_idx] = true;
    }

    for (size_t i = index_of_first_unanchored; i < extra_perims.size(); i++) {
        bool change = false;
        for (size_t path_idx = index_of_first_unanchored; path_idx < extra_perims.size(); path_idx++) {
            if (processed[path_idx])
                       continue;
            auto processed_dep = std::find_if(dependencies[path_idx].begin(), dependencies[path_idx].end(),
                                              [&](size_t dep) { return processed[dep]; });
            if (processed_dep != dependencies[path_idx].end()) {
                for (auto it = dependencies[path_idx].begin(); it != dependencies[path_idx].end();) {
                    if (!processed[*it]) {
                        dependencies[*it].insert(path_idx);
                        dependencies[path_idx].erase(it++);
                    } else {
                        ++it;
                    }
                }
                processed[path_idx] = true;
                change              = true;
            }
        }
        if (!change) {
            break;
        }
    }

    Point current_point = extra_perims.begin()->first_point();

    ExtrusionPaths sorted_paths{};
    size_t         null_idx = size_t(-1);
    size_t         next_idx = null_idx;
    bool           reverse  = false;
    while (true) {
        if (next_idx == null_idx) { // find next pidx to print
            double dist = std::numeric_limits<double>::max();
            for (size_t path_idx = 0; path_idx < extra_perims.size(); path_idx++) {
                if (!dependencies[path_idx].empty())
                    continue;
                const auto &path   = extra_perims[path_idx];
                double      dist_a = (path.first_point() - current_point).cast<double>().squaredNorm();
                if (dist_a < dist) {
                    dist     = dist_a;
                    next_idx = path_idx;
                    reverse  = false;
                }
                double dist_b = (path.last_point() - current_point).cast<double>().squaredNorm();
                if (dist_b < dist) {
                    dist     = dist_b;
                    next_idx = path_idx;
                    reverse  = true;
                }
            }
            if (next_idx == null_idx) {
                       break;
            }
        } else {
            // we have valid next_idx, add it to the sorted paths, update dependencies, update current point and potentialy set new next_idx
            ExtrusionPath path = extra_perims[next_idx];
            if (reverse) {
                path.reverse();
            }
            sorted_paths.push_back(path);
            assert(dependencies[next_idx].empty());
            dependencies[next_idx].insert(null_idx);
            current_point = sorted_paths.back().last_point();
            for (size_t path_idx = 0; path_idx < extra_perims.size(); path_idx++) {
                dependencies[path_idx].erase(next_idx);
            }
            double dist = std::numeric_limits<double>::max();
            next_idx    = null_idx;

            for (size_t path_idx = next_idx + 1; path_idx < extra_perims.size(); path_idx++) {
                if (!dependencies[path_idx].empty()) {
                    continue;
                }
                const ExtrusionPath &next_path = extra_perims[path_idx];
                double               dist_a    = (next_path.first_point() - current_point).cast<double>().squaredNorm();
                if (dist_a < dist) {
                    dist     = dist_a;
                    next_idx = path_idx;
                    reverse  = false;
                }
                double dist_b = (next_path.last_point() - current_point).cast<double>().squaredNorm();
                if (dist_b < dist) {
                    dist     = dist_b;
                    next_idx = path_idx;
                    reverse  = true;
                }
            }
            if (dist > scaled(5.0)) {
                next_idx = null_idx;
            }
        }
    }

    ExtrusionPaths reconnected;
    reconnected.reserve(sorted_paths.size());
    for (const ExtrusionPath &path : sorted_paths) {
        if (!reconnected.empty() && (reconnected.back().last_point() - path.first_point()).cast<double>().squaredNorm() <
                                        extrusion_spacing * extrusion_spacing * 4.0) {
            reconnected.back().polyline.points.insert(reconnected.back().polyline.points.end(), path.polyline.points.begin(),
                                                      path.polyline.points.end());
        } else {
            reconnected.push_back(path);
        }
    }

    ExtrusionPaths filtered;
    filtered.reserve(reconnected.size());
    for (ExtrusionPath &p : reconnected) {
        if (p.length() > 3 * extrusion_spacing) {
            filtered.push_back(p);
        }
    }

    return filtered;
}

#define EXTRA_PERIMETER_OFFSET_PARAMETERS jtSquare, 0.
// #define EXTRA_PERIM_DEBUG_FILES
// Function will generate extra perimeters clipped over nonbridgeable areas of the provided surface and returns both the new perimeters and
// Polygons filled by those clipped perimeters
// Orca: walls_width is the width of the walls between the edge of the island and infill_area.
std::tuple<std::vector<ExtrusionPaths>, Polygons> generate_extra_perimeters_over_overhangs(ExPolygons               infill_area,
                                                                                           const ExPolygon         &island,
                                                                                           const Polygons          &lower_slices_polygons,
                                                                                           int                      perimeter_count,
                                                                                           float                    walls_width,
                                                                                           const Flow              &overhang_flow,
                                                                                           double                   scaled_resolution,
                                                                                           const PrintObjectConfig &object_config,
                                                                                           const PrintConfig       &print_config)
{
    coord_t anchors_size = std::min(coord_t(scale_(EXTERNAL_INFILL_MARGIN)), overhang_flow.scaled_spacing() * (perimeter_count + 1));

    BoundingBox infill_area_bb = get_extents(infill_area).inflated(SCALED_EPSILON);
    Polygons optimized_lower_slices = ClipperUtils::clip_clipper_polygons_with_subject_bbox(lower_slices_polygons, infill_area_bb);
    Polygons overhangs  = diff(infill_area, optimized_lower_slices);

    if (overhangs.empty()) { return {}; }

    AABBTreeLines::LinesDistancer<Line> lower_layer_aabb_tree{to_lines(optimized_lower_slices)};
    Polygons                            anchors             = intersection(infill_area, optimized_lower_slices);
    Polygons                            inset_anchors       = diff(anchors,
                                                                   expand(overhangs, anchors_size + 0.1 * overhang_flow.scaled_width(), EXTRA_PERIMETER_OFFSET_PARAMETERS));
    Polygons                            inset_overhang_area = diff(infill_area, inset_anchors);

#ifdef EXTRA_PERIM_DEBUG_FILES
    {
        BoundingBox bbox = get_extents(inset_overhang_area);
        bbox.offset(scale_(1.));
        ::Slic3r::SVG svg(debug_out_path("inset_overhang_area").c_str(), bbox);
        for (const Line &line : to_lines(inset_anchors)) svg.draw(line, "purple", scale_(0.25));
        for (const Line &line : to_lines(inset_overhang_area)) svg.draw(line, "red", scale_(0.15));
        svg.Close();
    }
#endif

    const Polygons lower_slices_below_walls = ClipperUtils::clip_clipper_polygons_with_subject_bbox(lower_slices_polygons,
                                                                                                    infill_area_bb.inflated(2. * walls_width));

    Polygons inset_overhang_area_left_unfilled;

    std::vector<ExtrusionPaths> extra_perims; // overhang region -> extrusion paths
    for (const ExPolygon &overhang : union_ex(to_expolygons(inset_overhang_area))) {
        Polygons overhang_to_cover = to_polygons(overhang);
        Polygons expanded_overhang_to_cover = expand(overhang_to_cover, 1.1 * overhang_flow.scaled_spacing());
        Polygons shrinked_overhang_to_cover = shrink(overhang_to_cover, 0.1 * overhang_flow.scaled_spacing());

        Polygons real_overhang = intersection(overhang_to_cover, overhangs);
        if (real_overhang.empty()) {
            inset_overhang_area_left_unfilled.insert(inset_overhang_area_left_unfilled.end(), overhang_to_cover.begin(),
                                                     overhang_to_cover.end());
            continue;
        }
        ExtrusionPaths &overhang_region = extra_perims.emplace_back();

        Polygons anchoring         = intersection(expanded_overhang_to_cover, inset_anchors);
        Polygons perimeter_polygon = offset(union_(expand(overhang_to_cover, 0.1 * overhang_flow.scaled_spacing()), anchoring),
                                            -overhang_flow.scaled_spacing() * 0.6);

        // Orca: Measure what holds the overhang from below its walls too. Over a thin support the infill area has little or no
        // anchor of its own, and a bridge between two of them would look like an overhang that nothing holds.
        // Grow the overhang in small steps inside the island, so that a support across a slot or a gap does not count.
        const ExPolygons real_overhang_ex   = union_ex(real_overhang);
        Polygons         overhang_and_walls = real_overhang;
        for (Polygons &walls : Algorithm::expand_expolygons(real_overhang_ex, diff_ex(ExPolygons{island}, real_overhang_ex), walls_width,
                                                            scaled<float>(0.2), std::numeric_limits<size_t>::max()))
            append(overhang_and_walls, std::move(walls));
        overhang_and_walls = union_(overhang_and_walls);

        Polygons hanging               = diff(overhang_and_walls, lower_slices_below_walls);
        Polygon  anchoring_convex_hull = Geometry::convex_hull(intersection(overhang_and_walls, lower_slices_below_walls));
        double   unbridgeable_area     = area(diff(hanging, {anchoring_convex_hull}));

        auto [dir, unsupp_dist] = detect_bridging_direction(hanging, lower_slices_below_walls);

#ifdef EXTRA_PERIM_DEBUG_FILES
        {
            BoundingBox bbox = get_extents(anchoring_convex_hull);
            bbox.offset(scale_(1.));
            ::Slic3r::SVG svg(debug_out_path("bridge_check").c_str(), bbox);
            for (const Line &line : to_lines(perimeter_polygon)) svg.draw(line, "purple", scale_(0.25));
            for (const Line &line : to_lines(real_overhang)) svg.draw(line, "red", scale_(0.20));
            for (const Line &line : to_lines(anchoring_convex_hull)) svg.draw(line, "green", scale_(0.15));
            for (const Line &line : to_lines(anchoring)) svg.draw(line, "yellow", scale_(0.10));
            for (const Line &line : to_lines(diff_ex(perimeter_polygon, {anchoring_convex_hull}))) svg.draw(line, "black", scale_(0.10));
            for (const Line &line : to_lines(diff_pl(to_polylines(diff(real_overhang, anchors)), expand(anchors, float(SCALED_EPSILON)))))
                svg.draw(line, "blue", scale_(0.30));
            svg.Close();
        }
#endif

        if (unbridgeable_area < 0.2 * area(hanging) && unsupp_dist < total_length(hanging) * 0.2) {
            inset_overhang_area_left_unfilled.insert(inset_overhang_area_left_unfilled.end(),overhang_to_cover.begin(),overhang_to_cover.end());
            perimeter_polygon.clear();
        } else {
            //  fill the overhang with perimeters
            int continuation_loops = 2;
            while (continuation_loops >= 0) {
                auto prev = perimeter_polygon;
                // prepare next perimeter lines
                Polylines perimeter = intersection_pl(to_polylines(perimeter_polygon), shrinked_overhang_to_cover);

                // do not add the perimeter to result yet, first check if perimeter_polygon is not empty after shrinking - this would mean
                //  that the polygon was possibly too small for full perimeter loop and in that case try gap fill first
                perimeter_polygon = union_(perimeter_polygon, anchoring);
                perimeter_polygon = intersection(offset(perimeter_polygon, -overhang_flow.scaled_spacing()), expanded_overhang_to_cover);

                if (perimeter_polygon.empty()) { // fill possible gaps of single extrusion width
                    Polygons shrinked = intersection(offset(prev, -0.3 * overhang_flow.scaled_spacing()), expanded_overhang_to_cover);
                    if (!shrinked.empty()) {
                        extrusion_paths_append(overhang_region, reconnect_polylines(perimeter, overhang_flow.scaled_spacing()),
                                               ExtrusionRole::erOverhangPerimeter, overhang_flow.mm3_per_mm(), overhang_flow.width(),
                                               overhang_flow.height());
                    }

                    Polylines  fills;
                    ExPolygons gap = shrinked.empty() ? offset_ex(prev, overhang_flow.scaled_spacing() * 0.5) : to_expolygons(shrinked);

                    for (const ExPolygon &ep : gap) {
                        ep.medial_axis(0.75 * overhang_flow.scaled_width(), 3.0 * overhang_flow.scaled_spacing(), &fills);
                    }
                    if (!fills.empty()) {
                        fills = intersection_pl(fills, shrinked_overhang_to_cover);
                        extrusion_paths_append(overhang_region, reconnect_polylines(fills, overhang_flow.scaled_spacing()),
                                               ExtrusionRole::erOverhangPerimeter, overhang_flow.mm3_per_mm(), overhang_flow.width(),
                                               overhang_flow.height());
                    }
                    break;
                } else {
                    extrusion_paths_append(overhang_region, reconnect_polylines(perimeter, overhang_flow.scaled_spacing()),
                                           ExtrusionRole::erOverhangPerimeter, overhang_flow.mm3_per_mm(), overhang_flow.width(),
                                           overhang_flow.height());
                }

                if (intersection(perimeter_polygon, real_overhang).empty()) { continuation_loops--; }

                if (prev == perimeter_polygon) {
#ifdef EXTRA_PERIM_DEBUG_FILES
                    BoundingBox bbox = get_extents(perimeter_polygon);
                    bbox.offset(scale_(5.));
                    ::Slic3r::SVG svg(debug_out_path("perimeter_polygon").c_str(), bbox);
                    for (const Line &line : to_lines(perimeter_polygon)) svg.draw(line, "blue", scale_(0.25));
                    for (const Line &line : to_lines(overhang_to_cover)) svg.draw(line, "red", scale_(0.20));
                    for (const Line &line : to_lines(real_overhang)) svg.draw(line, "green", scale_(0.15));
                    for (const Line &line : to_lines(anchoring)) svg.draw(line, "yellow", scale_(0.10));
                    svg.Close();
#endif
                    break;
                }
            }

            perimeter_polygon = expand(perimeter_polygon, 0.5 * overhang_flow.scaled_spacing());
            perimeter_polygon = union_(perimeter_polygon, anchoring);
            inset_overhang_area_left_unfilled.insert(inset_overhang_area_left_unfilled.end(), perimeter_polygon.begin(),perimeter_polygon.end());

#ifdef EXTRA_PERIM_DEBUG_FILES
            BoundingBox bbox = get_extents(inset_overhang_area);
            bbox.offset(scale_(2.));
            ::Slic3r::SVG svg(debug_out_path("pre_final").c_str(), bbox);
            for (const Line &line : to_lines(perimeter_polygon)) svg.draw(line, "blue", scale_(0.05));
            for (const Line &line : to_lines(anchoring)) svg.draw(line, "green", scale_(0.05));
            for (const Line &line : to_lines(overhang_to_cover)) svg.draw(line, "yellow", scale_(0.05));
            for (const Line &line : to_lines(inset_overhang_area_left_unfilled)) svg.draw(line, "red", scale_(0.05));
            svg.Close();
#endif
            overhang_region.erase(std::remove_if(overhang_region.begin(), overhang_region.end(),
                                                 [](const ExtrusionPath &p) { return p.empty(); }),
                                  overhang_region.end());

            if (!overhang_region.empty()) {
                // there is a special case, where the first (or last) generated overhang perimeter eats all anchor space.
                // When this happens, the first overhang perimeter is also a closed loop, and needs special check
                // instead of the following simple is_anchored lambda, which checks only the first and last point (not very useful on closed
                // polyline)
                bool first_overhang_is_closed_and_anchored =
                    (overhang_region.front().first_point() == overhang_region.front().last_point() &&
                     !intersection_pl(overhang_region.front().polyline.to_polyline(), optimized_lower_slices).empty());
                     
                auto is_anchored = [&lower_layer_aabb_tree](const ExtrusionPath &path) {
                    return lower_layer_aabb_tree.distance_from_lines<true>(path.first_point()) <= 0 ||
                           lower_layer_aabb_tree.distance_from_lines<true>(path.last_point()) <= 0;
                };
                if (!first_overhang_is_closed_and_anchored) {
                    std::reverse(overhang_region.begin(), overhang_region.end());
                } else {
                    size_t min_dist_idx = 0;
                    double min_dist = std::numeric_limits<double>::max();
                    for (size_t i = 0; i < overhang_region.front().polyline.size(); i++) {
                        Point p = overhang_region.front().polyline.points[i].to_point();
                        if (double d = lower_layer_aabb_tree.distance_from_lines<true>(p) < min_dist) {
                            min_dist = d;
                            min_dist_idx = i;
                        }
                    }
                    std::rotate(overhang_region.front().polyline.begin(), overhang_region.front().polyline.begin() + min_dist_idx,
                                overhang_region.front().polyline.end());
                }
                auto first_unanchored          = std::stable_partition(overhang_region.begin(), overhang_region.end(), is_anchored);
                int  index_of_first_unanchored = first_unanchored - overhang_region.begin();
                overhang_region = sort_extra_perimeters(overhang_region, index_of_first_unanchored, overhang_flow.scaled_spacing());
            }
        }
    }

#ifdef EXTRA_PERIM_DEBUG_FILES
    BoundingBox bbox = get_extents(inset_overhang_area);
    bbox.offset(scale_(2.));
    ::Slic3r::SVG svg(debug_out_path(("final" + std::to_string(rand())).c_str()).c_str(), bbox);
    for (const Line &line : to_lines(inset_overhang_area_left_unfilled)) svg.draw(line, "blue", scale_(0.05));
    for (const Line &line : to_lines(inset_overhang_area)) svg.draw(line, "green", scale_(0.05));
    for (const Line &line : to_lines(diff(inset_overhang_area, inset_overhang_area_left_unfilled))) svg.draw(line, "yellow", scale_(0.05));
    svg.Close();
#endif

    inset_overhang_area_left_unfilled = union_(inset_overhang_area_left_unfilled);

    return {extra_perims, diff(inset_overhang_area, inset_overhang_area_left_unfilled)};
}

void PerimeterGenerator::apply_extra_perimeters(ExPolygons &infill_area, const ExPolygon &island)
{
    if (!m_spiral_vase && this->lower_slices != nullptr && this->config->detect_overhang_wall && this->config->extra_perimeters_on_overhangs &&
        this->config->wall_loops > 0 && this->layer_id > this->object_config->raft_layers) {
        // Generate extra perimeters on overhang areas, and cut them to these parts only, to save print time and material
        const float walls_width = float(this->ext_perimeter_flow.scaled_width() + (this->config->wall_loops - 1) * this->perimeter_flow.scaled_width());
        auto [extra_perimeters, filled_area] = generate_extra_perimeters_over_overhangs(infill_area, island, this->lower_slices_polygons(),
                                                                                        this->config->wall_loops, walls_width, this->overhang_flow,
                                                                                        this->m_scaled_resolution, *this->object_config,
                                                                                        *this->print_config);
        if (!extra_perimeters.empty()) {
            ExtrusionEntityCollection *this_islands_perimeters = static_cast<ExtrusionEntityCollection *>(this->loops->entities.back());
            ExtrusionEntityCollection  new_perimeters{};
            new_perimeters.no_sort = this_islands_perimeters->no_sort;
            for (const ExtrusionPaths &paths : extra_perimeters) {
                new_perimeters.append(paths);
            }
            new_perimeters.append(this_islands_perimeters->entities);
            this_islands_perimeters->swap(new_perimeters);

            SurfaceCollection orig_surfaces = *this->fill_surfaces;
            this->fill_surfaces->clear();
            for (const auto &surface : orig_surfaces.surfaces) {
                auto new_surfaces = diff_ex({surface.expolygon}, filled_area);
                this->fill_surfaces->append(new_surfaces, surface);
            }
        }
    }
}

// Reorient loop direction
static void reorient_perimeters(ExtrusionEntityCollection &entities, bool steep_overhang_contour, bool steep_overhang_hole, bool reverse_internal_only)
{
    if (steep_overhang_hole || steep_overhang_contour) {
        for (auto entity : entities) {
            if (entity->is_loop()) {
                ExtrusionLoop *eloop = static_cast<ExtrusionLoop *>(entity);
                // Only reverse when needed
                bool need_reverse = ((eloop->loop_role() & elrHole) == elrHole) ? steep_overhang_hole : steep_overhang_contour;
                
                bool isExternal = false;
                if(reverse_internal_only){
                    for(auto path : eloop->paths){
                        if(path.role() == erExternalPerimeter){
                            isExternal = true;
                            break;
                        }
                    }
                }
                
                if (need_reverse && !isExternal) {
                    eloop->reverse();
                }
            }
        }
    }
}

// A loop made of nothing but overhang paths lies entirely off the lower layer.
static bool is_unsupported_loop(const ExtrusionEntity *entity)
{
    if (!entity->is_loop())
        return false;
    const ExtrusionPaths &paths = static_cast<const ExtrusionLoop *>(entity)->paths;
    return !paths.empty() && std::all_of(paths.begin(), paths.end(),
                                         [](const ExtrusionPath &path) { return path.role() == erOverhangPerimeter; });
}

// ORCA: A wall loop with nothing under it has nothing to lean on, so whatever the configured wall
// sequence it is extruded after the loops that anchor it, innermost first. A loop that runs alongside
// an anchored one belongs to the same wall stack and keeps its place ahead of the infill, which needs
// it as an anchor; one that touches nothing has only that infill to rest on, so it is flagged for the
// G-code writer to hold it back until the infill is down.
static void defer_unsupported_loops(const PerimeterGenerator &perimeter_generator, ExtrusionEntityCollection &entities)
{
    if (!perimeter_generator.config->unsupported_wall_last)
        return;

    ExtrusionEntitiesPtr &src = entities.entities;
    auto first_deferred = std::stable_partition(src.begin(), src.end(),
                                                [](const ExtrusionEntity *entity) { return !is_unsupported_loop(entity); });
    if (first_deferred == src.end())
        return;

    std::stable_sort(first_deferred, src.end(),
                     [](const ExtrusionEntity *lhs, const ExtrusionEntity *rhs) { return lhs->inset_idx > rhs->inset_idx; });

    auto collect_lines = [](const ExtrusionEntity *entity, Lines &out) {
        Polylines polylines;
        entity->collect_polylines(polylines);
        append(out, to_lines(polylines));
    };

    Lines anchored;
    for (auto it = src.begin(); it != first_deferred; ++it)
        collect_lines(*it, anchored);

    std::vector<ExtrusionLoop *> unattached;
    for (auto it = first_deferred; it != src.end(); ++it)
        unattached.emplace_back(static_cast<ExtrusionLoop *>(*it));

    // A loop leaning on a loop that is itself anchored is anchored as well, so spread outwards from
    // the anchored loops until no unsupported loop is left touching what was reached.
    const double touch_distance = 1.5 * std::max(perimeter_generator.ext_perimeter_flow.scaled_spacing(),
                                                 perimeter_generator.perimeter_flow.scaled_spacing());
    while (!anchored.empty()) {
        AABBTreeLines::LinesDistancer<Line> distancer{std::move(anchored)};
        anchored.clear();
        for (ExtrusionLoop *&loop : unattached) {
            if (loop == nullptr)
                continue;
            const Points points = loop->as_polyline().points;
            if (std::any_of(points.begin(), points.end(),
                            [&distancer, touch_distance](const Point &point) { return distancer.distance_from_lines<false>(point) < touch_distance; })) {
                collect_lines(loop, anchored);
                loop = nullptr;
            }
        }
    }

    for (ExtrusionLoop *loop : unattached)
        if (loop != nullptr)
            loop->print_after_infill = true;
}

void PerimeterGenerator::process_classic()
{
    group_region_by_fuzzify(*this);

    // other perimeters
    m_mm3_per_mm               		= this->perimeter_flow.mm3_per_mm();
    coord_t perimeter_width         = this->perimeter_flow.scaled_width();
    coord_t perimeter_spacing       = this->perimeter_flow.scaled_spacing();

    // external perimeters
    m_ext_mm3_per_mm           		= this->ext_perimeter_flow.mm3_per_mm();
    coord_t ext_perimeter_width     = this->ext_perimeter_flow.scaled_width();

    coord_t ext_perimeter_spacing   = this->ext_perimeter_flow.scaled_spacing();
    coord_t ext_perimeter_spacing2;
    // Orca: ignore precise_outer_wall if wall_sequence is not InnerOuter
    if(config->precise_outer_wall && config->wall_sequence == WallSequence::InnerOuter)
        ext_perimeter_spacing2 = scaled<coord_t>(0.5f * (this->ext_perimeter_flow.width() + this->perimeter_flow.width()));
    else
        ext_perimeter_spacing2 = scaled<coord_t>(0.5f * (this->ext_perimeter_flow.spacing() + this->perimeter_flow.spacing()));

    // overhang perimeters
    m_mm3_per_mm_overhang      		= this->overhang_flow.mm3_per_mm();

    // solid infill
    coord_t solid_infill_spacing    = this->solid_infill_flow.scaled_spacing();

    // prepare grown lower layer slices for overhang detection
    if (this->lower_slices != nullptr && this->config->detect_overhang_wall) {
        // We consider overhang any part where the entire nozzle diameter is not supported by the
        // lower layer, so we take lower slices and offset them by half the nozzle diameter used
        // in the current layer
        double nozzle_diameter = this->print_config->nozzle_diameter.get_at(this->config->outer_wall_filament_id - 1);
        m_lower_slices_polygons = offset(*this->lower_slices, float(scale_(+nozzle_diameter / 2)));
    }

    // Calculate the minimum required spacing between two adjacent traces.
    // This should be equal to the nominal flow spacing but we experiment
    // with some tolerance in order to avoid triggering medial axis when
    // some squishing might work. Loops are still spaced by the entire
    // flow spacing; this only applies to collapsing parts.
    // For ext_min_spacing we use the ext_perimeter_spacing calculated for two adjacent
    // external loops (which is the correct way) instead of using ext_perimeter_spacing2
    // which is the spacing between external and internal, which is not correct
    // and would make the collapsing (thus the details resolution) dependent on
    // internal flow which is unrelated.
    coord_t min_spacing         = coord_t(perimeter_spacing      * (1 - INSET_OVERLAP_TOLERANCE));
    coord_t ext_min_spacing     = coord_t(ext_perimeter_spacing  * (1 - INSET_OVERLAP_TOLERANCE));
    bool    has_gap_fill 		= this->config->gap_infill_speed.get_at(get_extruder_index(*print_config, this->config->outer_wall_filament_id - 1)) > 0;
    // ORCA: Use the smaller width as the lower bound to avoid overestimating safe overlap
    const double gap_fill_min_width = 0.2 * std::min(perimeter_width, ext_perimeter_width) * (1 - INSET_OVERLAP_TOLERANCE);

    // BBS: this flow is for smaller external perimeter for small area
    coord_t ext_min_spacing_smaller = coord_t(ext_perimeter_spacing * (1 - SMALLER_EXT_INSET_OVERLAP_TOLERANCE));
    this->smaller_ext_perimeter_flow = this->ext_perimeter_flow;
    // BBS: to be checked
    this->smaller_ext_perimeter_flow = this->smaller_ext_perimeter_flow.with_width(SCALING_FACTOR *
        (ext_perimeter_width - 0.5 * SMALLER_EXT_INSET_OVERLAP_TOLERANCE * ext_perimeter_spacing));
    m_ext_mm3_per_mm_smaller_width = this->smaller_ext_perimeter_flow.mm3_per_mm();

    // prepare grown lower layer slices for overhang detection
    m_lower_polygons_series = generate_lower_polygons_series(this->perimeter_flow.width());
    if (ext_perimeter_width == perimeter_width){
        m_external_lower_polygons_series = m_lower_polygons_series;
    } else {
        m_external_lower_polygons_series = generate_lower_polygons_series(this->ext_perimeter_flow.width());
    }
    m_smaller_external_lower_polygons_series = generate_lower_polygons_series(this->smaller_ext_perimeter_flow.width());
    // we need to process each island separately because we might have different
    // extra perimeters for each one
    Surfaces all_surfaces = this->slices->surfaces;

    process_no_bridge(all_surfaces, perimeter_spacing, ext_perimeter_width);
    // BBS: don't simplify too much which influence arc fitting when export gcode if arc_fitting is enabled
    double surface_simplify_resolution = (print_config->enable_arc_fitting.value == ArcFittingMode::Enabled && !this->has_fuzzy_skin) ? 0.2 * m_scaled_resolution : m_scaled_resolution;
    //BBS: reorder the surface to reduce the travel time
    ExPolygons surface_exp;
    for (const Surface &surface : all_surfaces)
        surface_exp.push_back(surface.expolygon);
    std::vector<size_t> surface_order = chain_expolygons(surface_exp);
    // ORCA: no one-wall option has a surface to act on without the shell behind it, see
    // has_top_shell_layers() / has_bottom_shell_layers(). Gated here so every use below - including the
    // topmost and first layers - sees the same answer.
    const bool only_one_wall_top         = this->config->only_one_wall_top && has_top_shell_layers(*this->config);
    const bool only_one_wall_first_layer = this->config->only_one_wall_first_layer && has_bottom_shell_layers(*this->config);
    // The first layer is only_one_wall_first_layer's.
    const bool only_one_wall_bottom      = this->config->only_one_wall_bottom && has_bottom_shell_layers(*this->config) && this->lower_slices != nullptr;
    for (size_t order_idx = 0; order_idx < surface_order.size(); order_idx++) {
        const Surface &surface = all_surfaces[surface_order[order_idx]];
        // detect how many perimeters must be generated for this island
        int loop_number = this->config->wall_loops + surface.extra_perimeters - 1;  // 0-indexed loops
        int sparse_infill_density = this->config->sparse_infill_density.value;
        if (this->config->alternate_extra_wall && this->layer_id % 2 == 1 && !m_spiral_vase && sparse_infill_density > 0) // add alternating extra wall
            loop_number++;
        if (this->layer_id == object_config->raft_layers && only_one_wall_first_layer)
            loop_number = 0;
        // Set the topmost layer to be one wall
        if (loop_number > 0 && only_one_wall_top && this->upper_slices == nullptr)
            loop_number = 0;

        ExPolygons last        = union_ex(surface.expolygon.simplify_p(surface_simplify_resolution));
        ExPolygons gaps;
        ExPolygons top_fills;
        ExPolygons fill_clip;
        // ORCA: only_one_wall_top/bottom, all empty unless this island has a top or bottom surface on this layer. See the
        // post-onion reduction below: the regions to keep clear of inner walls, the space freed by the dropped
        // walls (goes to infill, not left as a void) and the space held by the kept ones (withheld from the fill).
        ExPolygons one_wall_top_region;
        ExPolygons one_wall_bottom_region;
        ExPolygons one_wall_reclaimed;
        Polygons   one_wall_kept_bands;
        bool       apply_one_wall_top = false;
        if (loop_number >= 0) {
            // In case no perimeters are to be generated, loop_number will equal to -1.
            std::vector<PerimeterGeneratorLoops> contours(loop_number+1);    // depth => loops
            std::vector<PerimeterGeneratorLoops> holes(loop_number+1);       // depth => loops
            ThickPolylines thin_walls;
            // we loop one time more than needed in order to find gaps after the last perimeter was applied
            for (int i = 0;; ++ i) {  // outer loop is 0
                // Calculate next onion shell of perimeters.
                ExPolygons offsets;
                ExPolygons offsets_with_smaller_width;
                if (i == 0) {
                    // look for thin walls
                    if (this->config->detect_thin_wall) {
                        // the minimum thickness of a single loop is:
                        // ext_width/2 + ext_spacing/2 + spacing/2 + width/2
                        offsets = offset2_ex(last,
                            -float(ext_perimeter_width / 2. + ext_min_spacing / 2. - 1),
                            +float(ext_min_spacing / 2. - 1));
                        // the following offset2 ensures almost nothing in @thin_walls is narrower than $min_width
                        // (actually, something larger than that still may exist due to mitering or other causes)
                        coord_t min_width = coord_t(scale_(this->ext_perimeter_flow.nozzle_diameter() / 3));
                        ExPolygons expp = opening_ex(
                            // medial axis requires non-overlapping geometry
                            diff_ex(last, offset(offsets, float(ext_perimeter_width / 2.) + ClipperSafetyOffset)),
                            float(min_width / 2.));
                        // the maximum thickness of our thin wall area is equal to the minimum thickness of a single loop
                        for (ExPolygon &ex : expp)
                            ex.medial_axis(min_width, ext_perimeter_width + ext_perimeter_spacing2, &thin_walls);
                    } else {
                        coord_t ext_perimeter_smaller_width = this->smaller_ext_perimeter_flow.scaled_width();
                        for (const ExPolygon& expolygon : last) {
                            // BBS: judge whether it's narrow but not too long island which is hard to place two line
                            ExPolygons expolys;
                            expolys.push_back(expolygon);
                            ExPolygons offset_result = offset2_ex(expolys,
                                -float(ext_perimeter_width / 2. + ext_min_spacing_smaller / 2.),
                                +float(ext_min_spacing_smaller / 2.));
                            if (offset_result.empty() &&
                                expolygon.area() < (double)(ext_perimeter_width + ext_min_spacing_smaller) * scale_(narrow_loop_length_threshold)) {
                                // BBS: for narrow external loop, use smaller line width
                                ExPolygons temp_result = offset_ex(expolygon, -float(ext_perimeter_smaller_width / 2.));
                                offsets_with_smaller_width.insert(offsets_with_smaller_width.end(), temp_result.begin(), temp_result.end());
                            }
                            else {
                                //BBS: for not narrow loop, use normal external perimeter line width
                                ExPolygons temp_result = offset_ex(expolygon, -float(ext_perimeter_width / 2.));
                                offsets.insert(offsets.end(), temp_result.begin(), temp_result.end());
                            }
                        }
                    }
                    if (m_spiral_vase && (offsets.size() > 1 || offsets_with_smaller_width.size() > 1)) {
                        // Remove all but the largest area polygon.
                        keep_largest_contour_only(offsets);
                        //BBS
                        if (offsets.empty())
                            //BBS: only have small width loop, then keep the largest in spiral vase mode
                            keep_largest_contour_only(offsets_with_smaller_width);
                        else
                            //BBS: have large area, clean the small width loop
                            offsets_with_smaller_width.clear();
                    }
                } else {
                    //FIXME Is this offset correct if the line width of the inner perimeters differs
                    // from the line width of the infill?
                    coord_t distance = (i == 1) ? ext_perimeter_spacing2 : perimeter_spacing;
                    //BBS
                    //offsets = this->config->thin_walls ?
                        // This path will ensure, that the perimeters do not overfill, as in
                        // prusa3d/Slic3r GH #32, but with the cost of rounding the perimeters
                        // excessively, creating gaps, which then need to be filled in by the not very
                        // reliable gap fill algorithm.
                        // Also the offset2(perimeter, -x, x) may sometimes lead to a perimeter, which is larger than
                        // the original.
                        //offset2_ex(last,
                        //        - float(distance + min_spacing / 2. - 1.),
                        //        float(min_spacing / 2. - 1.)) :
                        // If "detect thin walls" is not enabled, this paths will be entered, which
                        // leads to overflows, as in prusa3d/Slic3r GH #32
                        //offset_ex(last, - float(distance));

                    //BBS: For internal perimeter, we should "enable" thin wall strategy in which offset2 is used to
                    // remove too closed line, so that gap fill can be used for such internal narrow area in following
                    // handling.
                    offsets = offset2_ex(last,
                        -float(distance + min_spacing / 2. - 1.),
                        float(min_spacing / 2. - 1.));
                    // look for gaps
                    if (has_gap_fill)
                        // not using safety offset here would "detect" very narrow gaps
                        // (but still long enough to escape the area threshold) that gap fill
                        // won't be able to fill but we'd still remove from infill area
                        append(gaps, diff_ex(
                            offset(last,    - float(0.5 * distance)),
                            offset(offsets,   float(0.5 * distance + 10))));  // safety offset
                }
                if (offsets.empty() && offsets_with_smaller_width.empty()) {
                    // Store the number of loops actually generated.
                    loop_number = i - 1;
                    // No region left to be filled in.
                    last.clear();
                    break;
                } else if (i > loop_number) {
                    // If i > loop_number, we were looking just for gaps.
                    break;
                }
                {
                    for (const ExPolygon& expolygon : offsets) {
                        // Outer contour may overlap with an inner contour,
                        // inner contour may overlap with another inner contour,
                        // outer contour may overlap with itself.
                        //FIXME evaluate the overlaps, annotate each point with an overlap depth,
                        // compensate for the depth of intersection.
                        contours[i].emplace_back(expolygon.contour, i, true);

                        if (!expolygon.holes.empty()) {
                            holes[i].reserve(holes[i].size() + expolygon.holes.size());
                            for (const Polygon& hole : expolygon.holes)
                                holes[i].emplace_back(hole, i, false);
                        }
                    }

                    //BBS: save perimeter loop which use smaller width
                    if (i == 0) {
                        for (const ExPolygon& expolygon : offsets_with_smaller_width) {
                            contours[i].emplace_back(PerimeterGeneratorLoop(expolygon.contour, i, true, true));
                            if (!expolygon.holes.empty()) {
                                holes[i].reserve(holes[i].size() + expolygon.holes.size());
                                for (const Polygon& hole : expolygon.holes)
                                    holes[i].emplace_back(PerimeterGeneratorLoop(hole, i, false, true));
                            }
                        }
                    }
                }

                last = std::move(offsets);

                // ORCA: a thin wall hole has no room for gap fill or an inner wall anywhere beside its outer wall, a
                // narrow wall hole none for an inner wall, the room the next loop is offset by below.
                if (i == 0 && ! holes[0].empty()) {
                    auto reach = [&last](double room) {
                        return to_polygons(offset2_ex(last, -float(room), float(room) + float(SCALED_EPSILON)));
                    };
                    auto out_of_reach = [](const Polygon &hole, const Polygons &reach) {
                        return intersection_pl(Polylines{ hole.split_at_first_point() },
                            ClipperUtils::clip_clipper_polygons_with_subject_bbox(reach, get_extents(hole).inflated(SCALED_EPSILON))).empty();
                    };
                    // Only Inner/Outer/Inner orders narrow wall holes apart.
                    const bool     narrow_holes_ordered = this->config->wall_sequence == WallSequence::InnerOuterInner;
                    const Polygons gap_fill_reach       = reach(0.5 * (ext_perimeter_spacing2 + gap_fill_min_width));
                    const Polygons inner_wall_reach     = narrow_holes_ordered ? reach(ext_perimeter_spacing2 + min_spacing / 2.) : Polygons();
                    for (PerimeterGeneratorLoop &hole : holes[0]) {
                        hole.is_thin_wall_hole   = out_of_reach(hole.polygon, gap_fill_reach);
                        hole.is_narrow_wall_hole = narrow_holes_ordered && out_of_reach(hole.polygon, inner_wall_reach);
                    }
                }

                // ORCA: only_one_wall_bottom, before the top reroute below replaces `last`.
                if (i == 0 && i != loop_number && only_one_wall_bottom) {
                    ExPolygons bottom_fills;
                    ExPolygons bottom_fill_clip;
                    this->split_bottom_surfaces(last, bottom_fills, bottom_fill_clip);
                    if (! bottom_fills.empty())
                        one_wall_bottom_region = top_fill_area(bottom_fills, bottom_fill_clip, ext_perimeter_spacing);
                }

                //BBS: refer to superslicer
                //store surface for top infill if only_one_wall_top
                if (i == 0 && i!=loop_number && only_one_wall_top && !surface.is_bridge() && this->upper_slices != NULL) {
                    if (top_fill_replaces_inner_walls(*this->config)) {
                        // ORCA: take the top fill and the keep-out region but leave `last` as the real geometry,
                        // so the onion follows it and the walls over the top are reduced in one step below.
                        ExPolygons non_top_polygons;
                        this->split_top_surfaces(last, top_fills, non_top_polygons, fill_clip);
                        apply_one_wall_top = !top_fills.empty();
                        // All the top fill covers, see docs/HLSD/only-one-wall-top.md.
                        if (apply_one_wall_top)
                            one_wall_top_region = top_fill_area(top_fills, fill_clip, ext_perimeter_spacing);
                    } else {
                        // Onion the not-top region only, so the remaining walls stop at the top boundary.
                        this->split_top_surfaces(last, top_fills, last, fill_clip);
                    }
                }

                if (i == loop_number && (! has_gap_fill || this->config->sparse_infill_density.value == 0)) {
                	// The last run of this loop is executed to collect gaps for gap fill.
                	// As the gap fill is either disabled or not
                	break;
                }
            }

            // ORCA: only_one_wall_top / only_one_wall_bottom reduction - drop the inner walls (depth > 0) running over
            // the top or bottom surface and take that space back from the gaps, leaving the surface with the outer wall
            // and its fill. Classic perimeters are closed loops, so a wall can only be kept or dropped whole; one that
            // merely grazes the surface (same tolerance as the Arachne clip) is kept and withheld from the fill instead.
            if (apply_one_wall_top || ! one_wall_bottom_region.empty()) {
                const ExPolygons  one_wall_region   = one_wall_top_region.empty()    ? one_wall_bottom_region :
                                                      one_wall_bottom_region.empty() ? one_wall_top_region :
                                                                                       union_ex(one_wall_top_region, one_wall_bottom_region);
                const BoundingBox top_region_bbox   = get_extents(one_wall_region).inflated(SCALED_EPSILON);
                const double      grazing_tolerance = 2. * double(perimeter_width);
                // The band a wall covers, taken around its centerline so the orientation of holes does not matter.
                auto wall_band = [perimeter_spacing](const Polygon &poly) {
                    Polygon centerline = poly;
                    centerline.make_counter_clockwise();
                    return diff(offset(centerline, float(perimeter_spacing) / 2.f),
                                offset(centerline, -float(perimeter_spacing) / 2.f));
                };
                Polygons dropped_wall_bands;
                auto reduce_over_top = [&](PerimeterGeneratorLoops &loops) {
                    loops.erase(std::remove_if(loops.begin(), loops.end(), [&](const PerimeterGeneratorLoop &loop) {
                        if (! get_extents(loop.polygon).overlap(top_region_bbox))
                            return false; // too far from the top to run over it
                        const Polyline centerline = loop.polygon.split_at_first_point();
                        const double   over       = over_top_length(centerline, one_wall_region, top_region_bbox);
                        if (over <= 0.)
                            return false; // no part of the wall runs over the top
                        // A wall wholly over the top goes. One that merely grazes it is kept whole, its footprint
                        // withheld from the top fill instead of slitting the loop open.
                        if (over < loop.polygon.length() - double(SCALED_EPSILON) && over < grazing_tolerance) {
                            append(one_wall_kept_bands, wall_band(loop.polygon));
                            return false;
                        }
                        append(dropped_wall_bands, wall_band(loop.polygon));
                        return true;
                    }), loops.end());
                };
                for (int d = 1; d <= loop_number; ++ d) {
                    reduce_over_top(contours[d]);
                    reduce_over_top(holes[d]);
                }
                if (! gaps.empty())
                    gaps = diff_ex(gaps, one_wall_region);
                if (! dropped_wall_bands.empty())
                    // ORCA: rounding leaves hairline slits between the bands of neighbouring walls, which would split the infill.
                    one_wall_reclaimed = diff_ex(union_safety_offset(dropped_wall_bands), one_wall_region);
            }

            // nest loops: holes first
            for (int d = 0; d <= loop_number; ++ d) {
                PerimeterGeneratorLoops &holes_d = holes[d];
                // loop through all holes having depth == d
                for (int i = 0; i < (int)holes_d.size(); ++ i) {
                    const PerimeterGeneratorLoop &loop = holes_d[i];
                    // find the hole loop that contains this one, if any
                    for (int t = d + 1; t <= loop_number; ++ t) {
                        for (int j = 0; j < (int)holes[t].size(); ++ j) {
                            PerimeterGeneratorLoop &candidate_parent = holes[t][j];
                            if (candidate_parent.polygon.contains(loop.polygon.first_point())) {
                                candidate_parent.children.push_back(loop);
                                holes_d.erase(holes_d.begin() + i);
                                -- i;
                                goto NEXT_LOOP;
                            }
                        }
                    }
                    // if no hole contains this hole, find the contour loop that contains it
                    for (int t = loop_number; t >= 0; -- t) {
                        for (int j = 0; j < (int)contours[t].size(); ++ j) {
                            PerimeterGeneratorLoop &candidate_parent = contours[t][j];
                            if (candidate_parent.polygon.contains(loop.polygon.first_point())) {
                                candidate_parent.children.push_back(loop);
                                holes_d.erase(holes_d.begin() + i);
                                -- i;
                                goto NEXT_LOOP;
                            }
                        }
                    }
                    NEXT_LOOP: ;
                }
            }
            // nest contour loops
            for (int d = loop_number; d >= 1; -- d) {
                PerimeterGeneratorLoops &contours_d = contours[d];
                // loop through all contours having depth == d
                for (int i = 0; i < (int)contours_d.size(); ++ i) {
                    const PerimeterGeneratorLoop &loop = contours_d[i];
                    // find the contour loop that contains it
                    for (int t = d - 1; t >= 0; -- t) {
                        for (size_t j = 0; j < contours[t].size(); ++ j) {
                            PerimeterGeneratorLoop &candidate_parent = contours[t][j];
                            if (candidate_parent.polygon.contains(loop.polygon.first_point())) {
                                candidate_parent.children.push_back(loop);
                                contours_d.erase(contours_d.begin() + i);
                                -- i;
                                goto NEXT_CONTOUR;
                            }
                        }
                    }
                    NEXT_CONTOUR: ;
                }
            }
            // at this point, all loops should be in contours[0]
            bool steep_overhang_contour = false;
            bool steep_overhang_hole    = false;
            if (!config->overhang_reverse) {
                // Skip steep overhang detection no reverse is specified
                steep_overhang_contour = true;
                steep_overhang_hole    = true;
            }
            ExtrusionEntityCollection entities = traverse_loops(*this, contours.front(), thin_walls, steep_overhang_contour, steep_overhang_hole);
            // All walls are counter-clockwise initially, so we don't need to reorient it if that's what we want
            if (config->overhang_reverse) {
                reorient_perimeters(entities, steep_overhang_contour, steep_overhang_hole,
                                    // Reverse internal only if the wall direction is auto
                                    this->config->overhang_reverse_internal_only);
            }

            // if brim will be printed, reverse the order of perimeters so that
            // we continue inwards after having finished the brim
            bool is_outer_wall_first = this->config->wall_sequence == WallSequence::OuterInner;
            // Orca: a contour with only a narrow wall hole beside it has nothing to sandwich, and prints the hole first,
            // then the contour, then the gap fill between them, as Arachne does.
            const PerimeterGeneratorLoops &island_loops = contours.front();
            const bool narrow_wall_hole_island = island_loops.size() == 1 && island_loops.front().children.size() == 1 &&
                                                 island_loops.front().children.front().is_narrow_wall_hole;
            if (is_outer_wall_first || this->outer_walls_first_for_brim())
                entities.reverse();
            // Orca: sandwich mode. Apply after 1st layer.
            else if ((this->config->wall_sequence == WallSequence::InnerOuterInner) && layer_id > 0 && !narrow_wall_hole_island){
                entities.reverse(); // reverse all entities - order them from external to internal
                if(entities.entities.size()>2){ // 3 walls minimum needed to do inner outer inner ordering
                    int position = 0; // index to run the re-ordering for multiple external perimeters in a single island.
                    int arr_i, arr_j = 0;    // indexes to run through the walls in the for loops
                    int outer, first_internal, second_internal, max_internal, current_perimeter; // allocate index values
                    
                    // Initiate reorder sequence to bring any index 1 (first internal) perimeters ahead of any second internal perimeters
                    // Leaving these out of order will result in print defects on the external wall as they will be extruded prior to any
                    // external wall. To do the re-ordering, we are creating two extrusion arrays - reordered_extrusions which will contain
                    // the reordered extrusions and skipped_extrusions will contain the ones that were skipped in the scan
                    ExtrusionEntityCollection reordered_extrusions, skipped_extrusions;
                    bool found_second_internal = false; // helper variable to indicate the start of a new island
                    
                    for(auto extrusion_to_reorder : entities.entities){ //scan the perimeters to reorder
                        switch (extrusion_to_reorder->inset_idx) {
                            case 0: // external perimeter
                                if(found_second_internal){ //new island - move skipped extrusions to reordered array
                                    for(auto extrusion_skipped : skipped_extrusions)
                                        reordered_extrusions.append(*extrusion_skipped);
                                    skipped_extrusions.clear();
                                }
                                reordered_extrusions.append(*extrusion_to_reorder);
                                break;
                            case 1: // first internal perimeter
                                reordered_extrusions.append(*extrusion_to_reorder);
                                break;
                            default: // second internal+ perimeter -> put them in the skipped extrusions array
                                skipped_extrusions.append(*extrusion_to_reorder);
                                found_second_internal = true;
                                break;
                        }
                    }
                    if(entities.entities.size()>reordered_extrusions.size()){
                        // we didnt find any more islands, so lets move the remaining skipped perimeters to the reordered extrusions list.
                        for(auto extrusion_skipped : skipped_extrusions)
                            reordered_extrusions.append(*extrusion_skipped);
                        skipped_extrusions.clear();
                    }
                    
                    // Now start the sandwich mode wall re-ordering using the reordered_extrusions as the basis
                    // scan to find the external perimeter, first internal, second internal and last perimeter in the island.
                    // We then advance the position index to move to the second "island" and continue until there are no more
                    // perimeters left.
                    while (position < reordered_extrusions.size()) {
                        outer = first_internal = second_internal = current_perimeter = -1; // initialise all index values to -1
                        max_internal = reordered_extrusions.size()-1; // initialise the maximum internal perimeter to the last perimeter on the extrusion list
                        // run through the walls to get the index values that need re-ordering until the first one for each
                        // is found. Start at "position" index to enable the for loop to iterate for multiple external
                        // perimeters in a single island
                        for (arr_i = position; arr_i < reordered_extrusions.size(); ++arr_i) {
                            switch (reordered_extrusions.entities[arr_i]->inset_idx) {
                                case 0: // external perimeter
                                    if (outer == -1)
                                        outer = arr_i;
                                    break;
                                case 1: // first internal wall
                                    if (first_internal==-1 && arr_i>outer && outer!=-1){
                                        first_internal = arr_i;
                                    }
                                    break;
                                case 2: // second internal wall
                                    if (second_internal == -1 && arr_i > first_internal && outer!=-1){
                                        second_internal = arr_i;
                                    }
                                    break;
                            }
                            if(outer >-1 && first_internal>-1 && second_internal>-1 && reordered_extrusions.entities[arr_i]->inset_idx == 0){ // found a new external perimeter after we've found all three perimeters to re-order -> this means we entered a new island.
                                arr_i=arr_i-1; //step back one perimeter
                                max_internal = arr_i; // new maximum internal perimeter is now this as we have found a new external perimeter, hence a new island.
                                break; // exit the for loop
                            }
                        }
                    
                        if (outer > -1 && first_internal > -1 && second_internal > -1) { // found perimeters to re-order?
                            ExtrusionEntityCollection inner_outer_extrusions; // temporary collection to hold extrusions for reordering
            
                            for (arr_j = max_internal; arr_j >=position; --arr_j){ // go inside out towards the external perimeter (perimeters in reverse order) and store all internal perimeters until the first one identified with inset index 2
                                if(arr_j >= second_internal){
                                    inner_outer_extrusions.append(*reordered_extrusions.entities[arr_j]);
                                    current_perimeter++;
                                }
                            }
                            
                            for (arr_j = position; arr_j < second_internal; ++arr_j){ // go outside in and map the remaining perimeters (external and first internal wall(s)) using the outside in wall order
                                inner_outer_extrusions.append(*reordered_extrusions.entities[arr_j]);
                            }
                            
                            for(arr_j = position; arr_j <= max_internal; ++arr_j) // replace perimeter array with the new re-ordered array
                                entities.replace(arr_j, *inner_outer_extrusions.entities[arr_j-position]);
                        } else
                            break;
                        // go to the next perimeter from the current position to continue scanning for external walls in the same island
                        position = arr_i + 1;
                    }
                }
            }
            
            defer_unsupported_loops(*this, entities);

            // append perimeters for this slice as a collection
            if (! entities.empty())
                this->loops->append(entities);

        } // for each loop of an island

        // fill gaps
        if (! gaps.empty()) { // collapse
            double min = gap_fill_min_width;
            double max = 2. * perimeter_spacing;
            ExPolygons gaps_ex = diff_ex(
                //FIXME offset2 would be enough and cheaper.
                opening_ex(gaps, float(min / 2.)),
                offset2_ex(gaps, - float(max / 2.), float(max / 2. + ClipperSafetyOffset)));
            ThickPolylines polylines;
            for (ExPolygon& ex : gaps_ex) {
                //BBS: Use DP simplify to avoid duplicated points and accelerate medial-axis calculation as well.
                ex.douglas_peucker(surface_simplify_resolution);
                ex.medial_axis(min, max, &polylines);
            }

#ifdef GAPS_OF_PERIMETER_DEBUG_TO_SVG
            {
                static int irun = 0;
                BoundingBox bbox_svg;
                bbox_svg.merge(get_extents(gaps_ex));
                {
                    std::stringstream stri;
                    stri << "debug_gaps_ex_" << irun << ".svg";
                    SVG svg(stri.str(), bbox_svg);
                    svg.draw(to_polylines(gaps_ex), "blue", 0.5);
                    svg.Close();
                }
                ++ irun;
            }
#endif
            // SoftFever: filter out tiny gap fills
            polylines.erase(std::remove_if(polylines.begin(), polylines.end(),
                [&](const ThickPolyline& p) {
                    return p.length() < scale_(config->filter_out_gap_fill.value);
                }), polylines.end());


            if (! polylines.empty()) {
				ExtrusionEntityCollection gap_fill;
				variable_width(polylines, erGapFill, this->solid_infill_flow, gap_fill.entities);
                /*  Make sure we don't infill narrow parts that are already gap-filled
                    (we only consider this surface's gaps to reduce the diff() complexity).
                    Growing actual extrusions ensures that gaps not filled by medial axis
                    are not subtracted from fill surfaces (they might be too short gaps
                    that medial axis skips but infill might join with other infill regions
                    and use zigzag).  */
                //FIXME Vojtech: This grows by a rounded extrusion width, not by line spacing,
                // therefore it may cover the area, but no the volume.
                Polygons gap_fill_covered = gap_fill.polygons_covered_by_width(10.f);
                last = diff_ex(last, gap_fill_covered);
                if (! one_wall_reclaimed.empty())
                    one_wall_reclaimed = diff_ex(one_wall_reclaimed, gap_fill_covered);
                this->gap_fill->append(std::move(gap_fill.entities));

			}
        }

        // create one more offset to be used as boundary for fill
        // we offset by half the perimeter spacing (to get to the actual infill boundary)
        // and then we offset back and forth by half the infill spacing to only consider the
        // non-collapsing regions
        coord_t inset =
            (loop_number < 0) ? 0 :
            (loop_number == 0) ?
                // one loop
                ext_perimeter_spacing / 2 :
                // two or more loops?
                perimeter_spacing / 2;
        
        // only apply infill overlap if we actually have one perimeter
        coord_t infill_peri_overlap = 0;
        coord_t top_infill_peri_overlap = 0;
        if (inset > 0) {
            if(this->layer_id == 0 || this->upper_slices == nullptr){
                infill_peri_overlap = coord_t(scale_(this->config->top_bottom_infill_wall_overlap.get_abs_value(unscale<double>(inset + solid_infill_spacing / 2))));
            }else{
                infill_peri_overlap = coord_t(scale_(this->config->infill_wall_overlap.get_abs_value(unscale<double>(inset + solid_infill_spacing / 2))));
                top_infill_peri_overlap = coord_t(scale_(this->config->top_bottom_infill_wall_overlap.get_abs_value(unscale<double>(inset + solid_infill_spacing / 2))));
            }
            inset -= infill_peri_overlap;
        }
        // simplify infill contours according to resolution
        Polygons pp;
        for (ExPolygon &ex : last)
            ex.simplify_p(m_scaled_resolution, &pp);
        ExPolygons not_filled_exp = union_ex(pp);
        // collapse too narrow infill areas
        coord_t min_perimeter_infill_spacing = coord_t(solid_infill_spacing * (1. - INSET_OVERLAP_TOLERANCE));

        ExPolygons infill_exp = offset2_ex(
            not_filled_exp,
            float(-inset - min_perimeter_infill_spacing / 2.),
            float(min_perimeter_infill_spacing / 2.));
        // append infill areas to fill_surfaces
        //if any top_fills, grow them by ext_perimeter_spacing/2 to have the real un-anchored fill
        ExPolygons top_infill_exp = top_fill_area(top_fills, fill_clip, ext_perimeter_spacing);
        // ORCA: only_one_wall_top - route the top fill around the walls kept despite grazing the top.
        if (!one_wall_kept_bands.empty())
            top_infill_exp = diff_ex(top_infill_exp, one_wall_kept_bands);
        if (!top_fills.empty()) {
            infill_exp = union_ex(infill_exp, offset_ex(top_infill_exp, double(top_infill_peri_overlap)));
        }
        // ORCA: only_one_wall_bottom - the same for the bottom fill, with the top/bottom overlap in either branch above.
        ExPolygons bottom_infill_exp = one_wall_kept_bands.empty() ? one_wall_bottom_region : diff_ex(one_wall_bottom_region, one_wall_kept_bands);
        if (!bottom_infill_exp.empty()) {
            const coord_t bottom_infill_peri_overlap = (this->layer_id == 0 || this->upper_slices == nullptr) ? infill_peri_overlap : top_infill_peri_overlap;
            infill_exp = union_ex(infill_exp, offset_ex(bottom_infill_exp, double(bottom_infill_peri_overlap)));
        }
        // ORCA: what the top and bottom fills do not cover of the dropped walls goes to infill.
        if (!one_wall_reclaimed.empty())
            infill_exp = union_ex(infill_exp, one_wall_reclaimed);
        this->fill_surfaces->append(infill_exp, stInternal);

        apply_extra_perimeters(infill_exp, surface.expolygon);

        // BBS: get the no-overlap infill expolygons
        {
            ExPolygons polyWithoutOverlap;
            if (min_perimeter_infill_spacing / 2 > infill_peri_overlap)
                polyWithoutOverlap = offset2_ex(
                    not_filled_exp,
                    float(-inset - min_perimeter_infill_spacing / 2.),
                    float(min_perimeter_infill_spacing / 2 - infill_peri_overlap));
            else
                polyWithoutOverlap = offset_ex(
                    not_filled_exp,
                    double(-inset - infill_peri_overlap));
            if (!top_fills.empty())
                polyWithoutOverlap = union_ex(polyWithoutOverlap, top_infill_exp);
            if (!bottom_infill_exp.empty())
                polyWithoutOverlap = union_ex(polyWithoutOverlap, bottom_infill_exp);
            if (!one_wall_reclaimed.empty())
                polyWithoutOverlap = union_ex(polyWithoutOverlap, one_wall_reclaimed);
            this->fill_no_overlap->insert(this->fill_no_overlap->end(), polyWithoutOverlap.begin(), polyWithoutOverlap.end());
        }

    } // for each island
}

//BBS:
void PerimeterGenerator::add_infill_contour_for_arachne( ExPolygons        infill_contour,
                                                         int                loops,
                                                         coord_t            ext_perimeter_spacing,
                                                         coord_t            perimeter_spacing,
                                                         coord_t            min_perimeter_infill_spacing,
                                                         coord_t            spacing,
                                                         bool               is_inner_part)
{
    if( offset_ex(infill_contour, -float(spacing / 2.)).empty() )
    {
        infill_contour.clear(); // Infill region is too small, so let's filter it out.
    }

    // create one more offset to be used as boundary for fill
    // we offset by half the perimeter spacing (to get to the actual infill boundary)
    // and then we offset back and forth by half the infill spacing to only consider the
    // non-collapsing regions
    coord_t insert = (loops < 0) ? 0: ext_perimeter_spacing;
    if (is_inner_part || loops > 0)
        insert = perimeter_spacing;

    insert = coord_t(scale_(this->config->infill_wall_overlap.get_abs_value(unscale<double>(insert))));

    Polygons inner_pp;
    for (ExPolygon &ex : infill_contour)
        ex.simplify_p(m_scaled_resolution, &inner_pp);

    this->fill_surfaces->append(offset2_ex(union_ex(inner_pp), float(-min_perimeter_infill_spacing / 2.), float(insert + min_perimeter_infill_spacing / 2.)), stInternal);

    append(*this->fill_no_overlap, offset2_ex(union_ex(inner_pp), float(-min_perimeter_infill_spacing / 2.), float(+min_perimeter_infill_spacing / 2.)));
}

// Orca: sacrificial bridge layer algorithm ported from SuperSlicer
void PerimeterGenerator::process_no_bridge(Surfaces& all_surfaces, coord_t perimeter_spacing, coord_t ext_perimeter_width)
{

    if (this->config->counterbore_hole_bridging == chbNone)
        return; // return if counterbore hole is not enabled

    //store surface for bridge infill to avoid unsupported perimeters (but the first one, this one is always good)
    if (this->lower_slices != NULL && !this->lower_slices->empty()) {
        const coordf_t bridged_infill_margin = scale_(BRIDGE_INFILL_MARGIN);

        for (size_t surface_idx = 0; surface_idx < all_surfaces.size(); surface_idx++) {
            Surface* surface = &all_surfaces[surface_idx];
            ExPolygons last = { surface->expolygon };
            //compute our unsupported surface
            ExPolygons unsupported = diff_ex(last, *this->lower_slices, ApplySafetyOffset::Yes);
            if (!unsupported.empty()) {
                //remove small overhangs
                ExPolygons unsupported_filtered = opening_ex(unsupported, perimeter_spacing);

                if (!unsupported_filtered.empty()) {
                    //to_draw.insert(to_draw.end(), last.begin(), last.end());
                    //extract only the useful part of the lower layer. The safety offset is really needed here.
                    ExPolygons support = diff_ex(last, unsupported, ApplySafetyOffset::Yes);
                    if (!unsupported.empty()) {
                        //only consider the part that can be bridged (really, by the bridge algorithm)
                        //first, separate into islands (ie, each ExPlolygon)
                        int numploy = 0;
                        //only consider the bottom layer that intersect unsupported, to be sure it's only on our island.
                        ExPolygonCollection lower_island(support);
                        //a detector per island
                        ExPolygons bridgeable;
                        for (ExPolygon unsupported : unsupported_filtered) {
                            BridgeDetector detector{ unsupported,
                                                    lower_island.expolygons,
                                                    perimeter_spacing / 4}; // Use a finer BridgeDetector. This affects coverage resolution, not extrusion spacing.
                            // ORCA: Relative/Align Bridge Angle
                            const double custom_angle_deg = this->config->bridge_angle.value;
                            const bool   relative_angle   = this->config->relative_bridge_angle.value;
                            const double detect_angle_rad = (custom_angle_deg > 0.0 && !relative_angle)
                                ? Geometry::deg2rad(custom_angle_deg) +
                                      (this->config->align_infill_direction_to_model ? this->m_model_rotation_rad : 0.0)
                                : 0.0;
                            if (detector.detect_angle(detect_angle_rad))
                                expolygons_append(bridgeable, union_ex(detector.coverage(-1, true)));
                        }
                        if (!bridgeable.empty() && !surface->expolygon.holes.empty()) { // keep out if cannot be bridged or no holes to bridge
                            const coordf_t bridge_anchor_offset = std::min({bridged_infill_margin, coordf_t(perimeter_spacing), coordf_t(ext_perimeter_width)});

                            // Handle filled vs partial counterbore bridging modes.
                            if (this->config->counterbore_hole_bridging.value == chbFilled) {
                                unsupported_filtered = offset_ex(unsupported_filtered, -perimeter_spacing);  // shrink it to survive the strict bridge-candidate filter

                                //we bridge everything, even the not-bridgeable bits
                                for (size_t i = 0; i < unsupported_filtered.size();) {
                                    ExPolygon& poly_unsupp = *(unsupported_filtered.begin() + i);
                                    Polygons contour_simplified = poly_unsupp.contour.simplify(perimeter_spacing);
                                    ExPolygon poly_unsupp_bigger = poly_unsupp;
                                    Polygons contour_bigger = offset(poly_unsupp_bigger.contour, bridged_infill_margin);
                                    if (contour_bigger.size() == 1) poly_unsupp_bigger.contour = contour_bigger[0];

                                    //check convex, has some bridge, not overhang
                                    if (contour_simplified.size() == 1 && contour_bigger.size() == 1 && contour_simplified[0].concave_points().size() == 0
                                        && intersection_ex(bridgeable, ExPolygons{ poly_unsupp }).size() > 0
                                        && diff_ex(ExPolygons{ poly_unsupp_bigger }, union_ex(last, offset_ex(bridgeable, bridged_infill_margin + perimeter_spacing / 2)), ApplySafetyOffset::Yes).size() == 0
                                    ) {
                                        //ok, keep it
                                        i++;
                                    } else {
                                        unsupported_filtered.erase(unsupported_filtered.begin() + i);
                                    }
                                }

                                unsupported_filtered = offset_ex(unsupported_filtered, perimeter_spacing + bridge_anchor_offset); // restore it back to its original size and add anchor
                                unsupported_filtered = intersection_ex(last, unsupported_filtered); // clamp to the original surface, to avoid creating new unsupported areas

                                for (ExPolygon& expol : unsupported_filtered) {
                                    // Remove holes that need sacrificial fill, but keep holes
                                    // whose wall is already supported by the lower layer.
                                    const float hole_wall_width = float(ext_perimeter_width / 2);
                                    for (size_t hole_idx = 0; hole_idx < expol.holes.size();) {
                                        Polygon hole_area_contour = expol.holes[hole_idx];
                                        hole_area_contour.make_counter_clockwise();

                                        const ExPolygons hole_area = { ExPolygon(hole_area_contour) };
                                        ExPolygons hole_wall_area = diff_ex(
                                            offset_ex(hole_area_contour, hole_wall_width),
                                            hole_area,
                                            ApplySafetyOffset::Yes);
                                        hole_wall_area = intersection_ex(hole_wall_area, ExPolygons{ expol }, ApplySafetyOffset::Yes);
                                        if (!hole_wall_area.empty() &&
                                            intersection_ex(hole_wall_area, *this->lower_slices, ApplySafetyOffset::Yes).empty())
                                            expol.holes.erase(expol.holes.begin() + hole_idx);
                                            // After erase(), the next hole shifts into the same index. So hole_idx
                                            // must not be incremented, otherwise the next hole would be skipped.
                                        else
                                            ++hole_idx; // keep this hole, it won't be bridged, so we need to keep it as a hole
                                    }

                                    //detect inside volume
                                    for (size_t surface_idx_other = 0; surface_idx_other < all_surfaces.size(); surface_idx_other++) {
                                        if (surface_idx == surface_idx_other) continue;
                                        if (intersection_ex(ExPolygons() = { expol }, ExPolygons() = { all_surfaces[surface_idx_other].expolygon }).size() > 0) {
                                            //this means that other_surf was inside an expol holes
                                            //as we removed them, we need to add a new one
                                            ExPolygons new_poly = offset2_ex(ExPolygons{ all_surfaces[surface_idx_other].expolygon }, double(-bridged_infill_margin - perimeter_spacing), double(perimeter_spacing));
                                            if (new_poly.size() == 1) {
                                                all_surfaces[surface_idx_other].expolygon = new_poly[0];
                                                expol.holes.push_back(new_poly[0].contour);
                                                expol.holes.back().make_clockwise();
                                            } else {
                                                for (size_t idx = 0; idx < new_poly.size(); idx++) {
                                                    Surface new_surf = all_surfaces[surface_idx_other];
                                                    new_surf.expolygon = new_poly[idx];
                                                    all_surfaces.push_back(new_surf);
                                                    expol.holes.push_back(new_poly[idx].contour);
                                                    expol.holes.back().make_clockwise();
                                                }
                                                all_surfaces.erase(all_surfaces.begin() + surface_idx_other);
                                                if (surface_idx_other < surface_idx) {
                                                    surface_idx--;
                                                    surface = &all_surfaces[surface_idx];
                                                }
                                                surface_idx_other--;
                                            }
                                        }
                                    }
                                }
                                //TODO: add other polys as holes inside this one (-margin)
                            } else { // if(this->config->counterbore_hole_bridging.value == chbBridges)
                                // Orca: Partial counterbore bridging is mask-based. Preserve the supported
                                // remainder and use simplified BridgeDetector coverage to derive the
                                // bridgeable counterbore span. The span is grown from supported material,
                                // shrunk back, stripped from the remaining normal surface, and expanded back.
                                // It is then prevented from intruding deeper into it than the explicit anchor overlap.
                                // Finally, add the allowed anchor band from it then remove the
                                // narrow hole-side wall contact, which must remain unbridgeable.

                                const ExPolygons remaining = diff_ex(last, unsupported_filtered, ApplySafetyOffset::Yes);

                                ExPolygons bridgeable_filtered;

                                for (ExPolygon& poly : bridgeable) {
                                    poly.simplify(perimeter_spacing, &bridgeable_filtered);
                                }
                                bridgeable_filtered = opening_ex(bridgeable_filtered, ext_perimeter_width);

                                // Get rid of coarseness of the resulted bridgeable area by using the original supported area as reference.
                                // This is to avoid keeping tiny bridgeable areas that are far from the supported area, or protrude into it.
                                bridgeable_filtered = union_ex(offset_ex(remaining, perimeter_spacing), bridgeable_filtered);
                                bridgeable_filtered = offset_ex(bridgeable_filtered, -perimeter_spacing);
                                bridgeable_filtered = diff_ex(bridgeable_filtered, remaining, ApplySafetyOffset::Yes);
                                bridgeable_filtered = opening_ex(bridgeable_filtered, ext_perimeter_width / 2); // filter noise from the diff_ex
                                bridgeable_filtered = offset_ex(bridgeable_filtered, perimeter_spacing);  // restore the size to the original bridgeable area
                                // Safety measure: Keep the bridge mask from intruding deeper into the
                                // supported anchor region than the explicit anchor overlap.
                                bridgeable_filtered = diff_ex(bridgeable_filtered, offset_ex(remaining, -bridge_anchor_offset));

                                ExPolygons bridge_anchor_areas = intersection_ex(remaining, offset_ex(unsupported_filtered, bridge_anchor_offset));
                                unsupported_filtered = union_ex(bridgeable_filtered, bridge_anchor_areas); // add bridge anchor
                                unsupported_filtered = opening_ex(unsupported_filtered, bridge_anchor_offset); // remove anchor area from hole-side walls, it must remain unbridgeable

                                // update 'last' only if we have a valid bridgeable area, otherwise we will lose the original unsupported area
                                if (!unsupported_filtered.empty())
                                    last = remaining;
                                // TODO: Fix the case with thin outer walls around the bridge (1~2 walls) where classic wall
                                // might generate two walls in a tiny space or non at all if "Detect thin walls" is not activated
                            }
                        } else {
                            unsupported_filtered.clear();
                        }
                    }

                    if (!unsupported_filtered.empty()) {

                        //add this directly to the infill list.
                        // this will avoid to throw wrong offsets into a good polygons
                        this->fill_surfaces->append(
                            unsupported_filtered,
                            stInternal);

                        // store the results
                        last = diff_ex(last, unsupported_filtered, ApplySafetyOffset::Yes);
                        //remove "thin air" polygons (note: it assumes that all polygons below will be extruded)
                        for (int i = 0; i < last.size(); i++) {
                            if (intersection_ex(support, ExPolygons() = { last[i] }).empty()) {
                                this->fill_surfaces->append(
                                    ExPolygons() = { last[i] },
                                    stInternal);
                                last.erase(last.begin() + i);
                                i--;
                            }
                        }
                    }
                }
            }
            if (last.size() == 0) {
                all_surfaces.erase(all_surfaces.begin() + surface_idx);
                surface_idx--;
            } else {
                surface->expolygon = last[0];
                for (size_t idx = 1; idx < last.size(); idx++) {
                    all_surfaces.emplace_back(*surface, last[idx]);
                }
            }
        }
    }
}

// ORCA:
// Inner Outer Inner wall ordering mode perimeter order optimisation functions

// Whether two Arachne lines touch: somewhere the gap between their centrelines is no more than the
// touching distance there. Each junction of one line is measured against the segments of the other,
// both ways, and the search stops at the first spot that touches.
// Arachne varies line width to fill the region (e.g. the odd centre line of a narrow wall is wider
// than nominal), so the touching distance is half the combined width at the closest points, not the
// nominal spacing. Widths are taken locally so a line widened in one place (a wedge tip, a wall
// transition) does not count as touching where it passes close to other perimeters. min_threshold keeps
// the nominal spacing threshold as the lower bound.
static bool arachne_lines_touch(const Arachne::ExtrusionLine &a, const Arachne::ExtrusionLine &b, double min_threshold, double slack = 0.)
{
    auto one_way = [min_threshold, slack](const Arachne::ExtrusionLine &from, const Arachne::ExtrusionLine &to) {
        for (const Arachne::ExtrusionJunction &j : from.junctions) {
            const Vec2d p = j.p.cast<double>();
            for (size_t k = 0; k + 1 < to.junctions.size(); ++k) {
                const Arachne::ExtrusionJunction &j0 = to.junctions[k];
                const Arachne::ExtrusionJunction &j1 = to.junctions[k + 1];
                const Vec2d  s0  = j0.p.cast<double>();
                const Vec2d  seg = j1.p.cast<double>() - s0;
                const double l2  = seg.squaredNorm();
                const double t   = l2 > 0. ? std::clamp((p - s0).dot(seg) / l2, 0., 1.) : 0.;
                const double w   = double(j0.w) + t * double(j1.w - j0.w); // width of `to` at the closest point
                const double touch_distance = std::max(min_threshold, 0.5 * (double(j.w) + w)) + slack;
                if ((s0 + t * seg - p).norm() <= touch_distance)
                    return true;
            }
        }
        return false;
    };
    return one_way(a, b) || one_way(b, a);
}

// ORCA: only_one_wall_top without top surface expansion generates the inner walls between the outer walls and the top
// surface, numbered from both edges, so a wall along the top surface can be inset 1 with other walls between it and the
// outer wall. Wall order follows these numbers: Inner/Outer and Outer/Inner order touching walls by inset,
// Inner/Outer/Inner prints inset 2+ before the outer wall and inset 1 after it. Walls chained from the outer walls
// (inset 1 touching one, inset k touching inset k - 1) keep their inset; any other wall takes one more than the deepest
// wall it touches, if any.
// outer_touch / inner_touch: the touching distance to an outer / an inner wall.
static void renumber_inner_walls_by_depth(const Arachne::VariableWidthLines &outer_walls, std::vector<Arachne::VariableWidthLines> &inner_walls,
                                          coord_t outer_touch, coord_t inner_touch, double slack)
{
    std::vector<Arachne::ExtrusionLine> lines;
    for (Arachne::VariableWidthLines &group : inner_walls)
        for (Arachne::ExtrusionLine &el : group)
            if (!el.empty())
                lines.emplace_back(std::move(el));
    if (lines.empty())
        return;

    // Lines whose bounding boxes, grown by the widest bead, do not overlap cannot touch.
    auto grown_bbox = [](const Arachne::ExtrusionLine &el) {
        BoundingBox bbox;
        coord_t     widest = 0;
        for (const Arachne::ExtrusionJunction &j : el.junctions) {
            bbox.merge(j.p);
            widest = std::max(widest, j.w);
        }
        return bbox.inflated(widest);
    };
    std::vector<BoundingBox> line_bboxes;
    line_bboxes.reserve(lines.size());
    for (const Arachne::ExtrusionLine &el : lines)
        line_bboxes.emplace_back(grown_bbox(el));
    // Integer coordinates put walls generated exactly the touching distance apart up to a few nanometres further.
    const double rounding        = double(scaled<coord_t>(0.001));
    const double outer_threshold = double(outer_touch) + rounding;
    const double inner_threshold = double(inner_touch) + rounding;
    auto touch = [&lines, &line_bboxes, inner_threshold, slack](size_t a, size_t b) {
        return line_bboxes[a].overlap(line_bboxes[b]) && arachne_lines_touch(lines[a], lines[b], inner_threshold, slack);
    };

    // Walls numbered from the outer walls.
    std::vector<size_t> depth(lines.size(), 0);
    std::vector<size_t> frontier;
    for (const Arachne::ExtrusionLine &outer : outer_walls) {
        const BoundingBox outer_bbox = grown_bbox(outer);
        for (size_t i = 0; i < lines.size(); ++i)
            if (depth[i] == 0 && lines[i].inset_idx == 1 && outer_bbox.overlap(line_bboxes[i]) && arachne_lines_touch(outer, lines[i], outer_threshold, slack)) {
                depth[i] = 1;
                frontier.push_back(i);
            }
    }
    std::vector<size_t> numbered = frontier;
    for (size_t level = 1; !frontier.empty(); ++level) {
        std::vector<size_t> next;
        for (size_t i = 0; i < lines.size(); ++i)
            if (depth[i] == 0 && lines[i].inset_idx == level + 1)
                for (size_t f : frontier)
                    if (touch(f, i)) {
                        depth[i] = level + 1;
                        next.push_back(i);
                        break;
                    }
        numbered.insert(numbered.end(), next.begin(), next.end());
        frontier = std::move(next);
    }

    // The other walls, working away from those.
    frontier = std::move(numbered);
    while (!frontier.empty()) {
        std::vector<size_t> next;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (depth[i] != 0)
                continue;
            size_t deepest = 0;
            for (size_t f : frontier)
                if (depth[f] > deepest && touch(f, i))
                    deepest = depth[f];
            if (deepest > 0) {
                depth[i] = deepest + 1;
                next.push_back(i);
            }
        }
        frontier = std::move(next);
    }

    // Group g holds the walls of inset g + 1, as the caller expects.
    inner_walls.clear();
    for (size_t i = 0; i < lines.size(); ++i) {
        if (depth[i] > 0)
            lines[i].inset_idx = depth[i];
        if (inner_walls.size() < lines[i].inset_idx)
            inner_walls.resize(lines[i].inset_idx);
        inner_walls[lines[i].inset_idx - 1].emplace_back(std::move(lines[i]));
    }
}

/**
 * @brief Finds all perimeters touching a given set of reference lines, given as indexes.
 *
 * @param entities The list of PerimeterGeneratorArachneExtrusion entities.
 * @param referenceIndices A set of indices representing the reference points.
 * @param threshold_external The minimum touching distance for a reference perimeter with inset index 0 
 * @param threshold_internal The minimum touching distance for a reference perimeter with inset index 1+ 
 * @param considered_inset_idx What perimeter inset index are we searching for (eg. if we are searching for first internal perimeters proximate to the current reference perimeter, this value should be set to 1 etc).
 * @param slack Added to the touching distance.
 * @return std::vector<int> A vector of indices representing the touching perimeters.
 */
std::vector<int> findAllTouchingPerimeters(const std::vector<PerimeterGeneratorArachneExtrusion>& entities, const std::unordered_set<int>& referenceIndices, size_t threshold_external, size_t threshold_internal , size_t considered_inset_idx, double slack) {
    std::unordered_set<int> touchingIndices;

    for (const int refIdx : referenceIndices) {
        const auto& referenceEntity = entities[refIdx];
        for (size_t i = 0; i < entities.size(); ++i) {
            // Skip already considered references and the reference entity
            if (referenceIndices.count(i) > 0) continue;
            const auto& entity = entities[i];
            if (entity.extrusion->inset_idx == 0) continue; // Ignore inset index 0 (external) perimeters from the re-ordering even if they are touching

            if (entity.extrusion->inset_idx != considered_inset_idx) { // Find Inset index perimeters that match the requested inset index
                continue; // skip if they dont match
            }
            
            // Add to touchingIndices if the lines touch.
            const double threshold = double(referenceEntity.extrusion->inset_idx == 0 ? threshold_external : threshold_internal);
            if (arachne_lines_touch(*referenceEntity.extrusion, *entity.extrusion, threshold, slack)) {
                touchingIndices.insert(i);
            }
        }
    }
    return std::vector<int>(touchingIndices.begin(), touchingIndices.end());
}

/**
 * @brief Reorders perimeters based on proximity to the reference perimeter
 *
 * This approach finds all perimeters touching the external perimeter first and then finds all perimeters touching these new ones until none are left
 * It ensures a level-by-level traversal, similar to BFS in graph theory.
 *
 * @param entities The list of PerimeterGeneratorArachneExtrusion entities.
 * @param referenceIndex The index of the reference perimeter.
 * @param threshold_external The distance threshold to consider for proximity for a reference perimeter with inset index 0
 * @param threshold_internal The distance threshold to consider for proximity for a reference perimeter with inset index 1+
 * @param slack Added to the touching distance.
 * @return std::vector<PerimeterGeneratorArachneExtrusion> The reordered list of perimeters based on proximity.
 */
std::vector<PerimeterGeneratorArachneExtrusion> reorderPerimetersByProximity(std::vector<PerimeterGeneratorArachneExtrusion> entities, size_t threshold_external, size_t threshold_internal, double slack) {
    std::vector<PerimeterGeneratorArachneExtrusion> reordered;
    std::unordered_set<int> includedIndices;

    // Function to reorder perimeters starting from a given reference index
    auto reorderFromReference = [&](int referenceIndex) {
        // Find first level touching perimeters. A first level line touching another outer wall is shared by both: the
        // odd centre line of a wall too narrow for two inner walls, or an inner wall that turns where a narrow wall
        // pinches and runs back along the other outer wall. Those outer walls join this island and are printed before
        // it too, holes first.
        std::vector<int> outerIndices{referenceIndex};
        std::vector<int> firstLevelTouchingIndices;
        for (size_t next = 0; next < outerIndices.size(); ++next)
            for (int idx : findAllTouchingPerimeters(entities, {outerIndices[next]}, threshold_external, threshold_internal, 1, slack)) {
                if (std::find(firstLevelTouchingIndices.begin(), firstLevelTouchingIndices.end(), idx) != firstLevelTouchingIndices.end())
                    continue;
                firstLevelTouchingIndices.push_back(idx);
                for (size_t i = 0; i < entities.size(); ++i)
                    if (entities[i].extrusion->inset_idx == 0 && includedIndices.count(int(i)) == 0 &&
                        std::find(outerIndices.begin(), outerIndices.end(), int(i)) == outerIndices.end() &&
                        arachne_lines_touch(*entities[i].extrusion, *entities[idx].extrusion, double(threshold_external), slack))
                        outerIndices.push_back(int(i));
            }
        std::stable_partition(outerIndices.begin(), outerIndices.end(),
                              [&entities](int idx) { return entities[idx].extrusion->is_closed && !entities[idx].is_contour; });
        // Bring the largest first level perimeter to the front
        // The longest first neighbour is most likely the dominant proximate perimeter
        // hence printing it immediately after the external perimeter should speed things up
        if (!firstLevelTouchingIndices.empty()) {
            auto maxIt = std::max_element(firstLevelTouchingIndices.begin(), firstLevelTouchingIndices.end(), [&entities](int a, int b) {
                return entities[a].extrusion->getLength() < entities[b].extrusion->getLength();
            });
            std::iter_swap(maxIt, firstLevelTouchingIndices.end() - 1);
        }
        // Insert first level perimeters into reordered list
        for (int idx : outerIndices) {
            reordered.push_back(entities[idx]);
            includedIndices.insert(idx);
        }

        for (int idx : firstLevelTouchingIndices) {
            if (includedIndices.count(idx) == 0) {
                reordered.push_back(entities[idx]);
                includedIndices.insert(idx);
            }
        }

        // Loop through all inset indices above 1
        size_t currentInsetIndex = 2;
        while (true) {
            std::unordered_set<int> currentLevelIndices(firstLevelTouchingIndices.begin(), firstLevelTouchingIndices.end());
            std::vector<int> currentLevelTouchingIndices = findAllTouchingPerimeters(entities, currentLevelIndices, threshold_external, threshold_internal, currentInsetIndex, slack);

            // Break if no more touching perimeters are found
            if (currentLevelTouchingIndices.empty()) {
                break;
            }

            // Exclude any already included indices from the current level touching indices
            currentLevelTouchingIndices.erase(
                std::remove_if(currentLevelTouchingIndices.begin(), currentLevelTouchingIndices.end(),
                    [&](int idx) { return includedIndices.count(idx) > 0; }),
                currentLevelTouchingIndices.end());

            // Bring the largest current level perimeter to the end
            if (!currentLevelTouchingIndices.empty()) {
                auto maxIt = std::max_element(currentLevelTouchingIndices.begin(), currentLevelTouchingIndices.end(), [&entities](int a, int b) {
                    return entities[a].extrusion->getLength() < entities[b].extrusion->getLength();
                });
                std::iter_swap(maxIt, currentLevelTouchingIndices.begin());
            }

            // Insert current level perimeters into reordered list
            for (int idx : currentLevelTouchingIndices) {
                if (includedIndices.count(idx) == 0) {
                    reordered.push_back(entities[idx]);
                    includedIndices.insert(idx);
                }
            }

            // Prepare for the next level
            firstLevelTouchingIndices = currentLevelTouchingIndices;
            currentInsetIndex++;
        }
    };

    // Loop through all perimeters and reorder starting from each inset index 0 perimeter
    for (size_t refIdx = 0; refIdx < entities.size(); ++refIdx) {
        if (entities[refIdx].extrusion->inset_idx == 0 && includedIndices.count(refIdx) == 0) {
            reorderFromReference(refIdx);
        }
    }

    // Append any remaining entities that were not included
    for (size_t i = 0; i < entities.size(); ++i) {
        if (includedIndices.count(i) == 0) {
            reordered.push_back(entities[i]);
        }
    }

    return reordered;
}

/**
 * @brief Reorders the vector to bring external perimeter (i.e. paths with inset index 0) that are also contours (i.e. external facing lines) to the front.
 *
 * This function uses a stable partition to move all external perimeter contour elements to the front of the vector,
 * while maintaining the relative order of non-contour elements.
 *
 * @param ordered_extrusions The vector of PerimeterGeneratorArachneExtrusion to reorder.
 */
void bringContoursToFront(std::vector<PerimeterGeneratorArachneExtrusion>& ordered_extrusions) {
    std::stable_partition(ordered_extrusions.begin(), ordered_extrusions.end(), [](const PerimeterGeneratorArachneExtrusion& extrusion) {
        return (extrusion.extrusion->is_contour() && extrusion.extrusion->inset_idx==0);
    });
}
// ORCA:
// Inner Outer Inner wall ordering mode perimeter order optimisation functions ended


// The walls of one outline, from either variable width generator.
struct VariableWidthWalls
{
    std::vector<Arachne::VariableWidthLines> walls;
    Polygons                                 inner_contour;
    ExPolygons                               gaps;
};

static TangoWallsParams make_tango_params(const PerimeterGenerator &generator)
{
    const ConfigOptionPercent &min_line_width = generator.layer_id == 0 ? generator.object_config->initial_layer_min_bead_width :
                                                                          generator.object_config->tango_min_line_width;
    const auto width = [&generator, &min_line_width](const Flow &flow) {
        const double nozzle    = flow.nozzle_diameter();
        const float  min_width = float(min_line_width.get_abs_value(nozzle));
        const float  max_width = float(generator.object_config->tango_max_line_width.get_abs_value(nozzle));
        // A line narrower than the layer is high does not hold its shape.
        const float  narrowest = std::min(flow.width(), std::max(flow.height(), min_width));
        return TangoWallsParams::Width{ flow.scaled_spacing(), flow.with_width(narrowest).scaled_spacing(),
                                           std::max(flow.scaled_spacing(), flow.with_width(max_width).scaled_spacing()) };
    };
    TangoWallsParams params;
    params.outer         = width(generator.ext_perimeter_flow);
    params.inner         = width(generator.perimeter_flow);
    if (generator.config->precise_outer_wall && generator.config->wall_sequence == WallSequence::InnerOuter)
        params.outer_wall_clearance = (generator.ext_perimeter_flow.scaled_width() - generator.ext_perimeter_flow.scaled_spacing()) / 2;
    params.min_step      = scaled<coord_t>(generator.ext_perimeter_flow.nozzle_diameter() / 3.);
    // The outline is already smaller by the rounded sides of the lines.
    // Thinner slivers beside the walls are noise.
    params.min_feature   = std::max(scaled<coord_t>(generator.object_config->tango_min_feature_size.get_abs_value(generator.ext_perimeter_flow.nozzle_diameter())) -
                                    (generator.ext_perimeter_flow.scaled_width() - generator.ext_perimeter_flow.scaled_spacing()), scaled<coord_t>(0.03));
    // Arachne leaves room for infill from one more line on.
    const bool for_infill = generator.object_config->tango_fill_narrow_spaces == TangoNarrowSpaces::Infill;
    params.narrow_infill = for_infill ? params.inner.nominal : 2 * generator.solid_infill_flow.scaled_spacing();
    params.infill_overlap = scaled<coord_t>(generator.config->infill_wall_overlap.get_abs_value(generator.perimeter_flow.spacing()));
    params.wall_count    = size_t(std::max(generator.config->wall_loops.value, 0));
    params.wall_count_preference = generator.object_config->tango_wall_count_preference;
    params.close_pockets = ! for_infill;
    params.outer_wall_width = generator.object_config->tango_outer_wall_width;
    if (generator.config->sparse_infill_density > 0)
        params.min_infill_area = generator.config->minimum_sparse_infill_area * Slic3r::sqr(scaled<double>(1.));
    return params;
}

static coord_t max_tango_gap_fill_spacing(const ConfigOptionPercent &max_width, const Flow &flow)
{
    const double width = max_width.get_abs_value(flow.nozzle_diameter());
    // A line narrower than the layer is high has no spacing.
    return width > flow.height() ? flow.with_width(float(width)).scaled_spacing() : 0;
}

// The parts of an area between these two widths that are on a top or bottom surface.
static ExPolygons strips_on_surfaces(const PerimeterGenerator &generator, const ExPolygons &area, coord_t min_width, coord_t max_width)
{
    const bool top = has_top_shell_layers(*generator.config), bottom = has_bottom_shell_layers(*generator.config);
    if (min_width >= max_width || area.empty() || ! (top || bottom))
        return {};
    const ExPolygons strips = diff_ex(opening_ex(area, 0.5f * float(min_width)), opening_ex(area, 0.5f * float(max_width)), ApplySafetyOffset::Yes);
    if (strips.empty())
        return {};
    const BoundingBox bbox         = get_extents(strips).inflated(SCALED_EPSILON);
    const auto        uncovered_by = [&strips, &bbox](const ExPolygons *slices) {
        return slices == nullptr ? strips : diff_ex(strips, ClipperUtils::clip_clipper_polygons_with_subject_bbox(*slices, bbox)); };
    ExPolygons uncovered;
    if (top) {
        const ExPolygons same_region = generator.object_config->interface_shells && generator.upper_slices_same_region != nullptr ?
                                           to_expolygons(generator.upper_slices_same_region->surfaces) : ExPolygons();
        uncovered = uncovered_by(generator.object_config->interface_shells && generator.upper_slices != nullptr ? &same_region : generator.upper_slices);
    }
    if (bottom)
        append(uncovered, uncovered_by(generator.lower_slices));
    // Without the slivers of a sloped side, and as wide as the strip.
    const float sliver = 0.25f * float(min_width);
    return intersection_ex(offset2_ex(union_ex(uncovered), -sliver, sliver + 0.5f * float(max_width)), offset_ex(strips, float(SCALED_EPSILON)));
}

// Thanks, Cura developers, for implementing an algorithm for generating perimeters with variable width (Arachne) that is based on the paper
// "A framework for adaptive width control of dense contour-parallel toolpaths in fused deposition modeling"
// ORCA: Tango walls share all of this but the generation of the walls themselves.
void PerimeterGenerator::process_arachne()
{
    group_region_by_fuzzify(*this);

    // other perimeters
    m_mm3_per_mm = this->perimeter_flow.mm3_per_mm();
    coord_t perimeter_spacing = this->perimeter_flow.scaled_spacing();

    // external perimeters
    m_ext_mm3_per_mm = this->ext_perimeter_flow.mm3_per_mm();
    coord_t ext_perimeter_width = this->ext_perimeter_flow.scaled_width();
    coord_t ext_perimeter_spacing = this->ext_perimeter_flow.scaled_spacing();
    coord_t ext_perimeter_spacing2 = scaled<coord_t>(0.5f * (this->ext_perimeter_flow.spacing() + this->perimeter_flow.spacing()));
    // overhang perimeters
    m_mm3_per_mm_overhang = this->overhang_flow.mm3_per_mm();

    // solid infill
    coord_t solid_infill_spacing = this->solid_infill_flow.scaled_spacing();

    // prepare grown lower layer slices for overhang detection
    if (this->lower_slices != nullptr && this->config->detect_overhang_wall) {
        // We consider overhang any part where the entire nozzle diameter is not supported by the
        // lower layer, so we take lower slices and offset them by half the nozzle diameter used
        // in the current layer
        double nozzle_diameter = this->print_config->nozzle_diameter.get_at(this->config->outer_wall_filament_id - 1);
        m_lower_slices_polygons = offset(*this->lower_slices, float(scale_(+nozzle_diameter / 2)));
    }

    Surfaces all_surfaces = this->slices->surfaces;

    process_no_bridge(all_surfaces, perimeter_spacing, ext_perimeter_width);
    // BBS: don't simplify too much which influence arc fitting when export gcode if arc_fitting is enabled
    double surface_simplify_resolution = (print_config->enable_arc_fitting.value == ArcFittingMode::Enabled && !this->has_fuzzy_skin) ? 0.2 * m_scaled_resolution : m_scaled_resolution;
    // ORCA: no one-wall option has a surface to act on without the shell behind it, see
    // has_top_shell_layers() / has_bottom_shell_layers(). Gated here so every use below - including the
    // topmost and first layers - sees the same answer.
    const bool only_one_wall_top         = this->config->only_one_wall_top && has_top_shell_layers(*this->config);
    const bool only_one_wall_first_layer = this->config->only_one_wall_first_layer && has_bottom_shell_layers(*this->config);
    // The first layer is only_one_wall_first_layer's.
    const bool only_one_wall_bottom      = this->config->only_one_wall_bottom && has_bottom_shell_layers(*this->config) && this->lower_slices != nullptr;
    // we need to process each island separately because we might have different
    // extra perimeters for each one
    // Each island is independent up to its outputs, so they are generated in parallel - a layer split into thousands
    // of islands (e.g. by colour painting) otherwise ran on one thread - and the outputs are then committed in the
    // original island order, which is what the extra overhang perimeters (applied to the last island's loops and to
    // all fill surfaces so far) depend on.
    struct ArachneSurfaceResult
    {
        ExtrusionEntityCollection loops;
        bool                      has_loops = false;
        ExPolygons                infill;
        ExPolygons                no_overlap;
        ExtrusionEntityCollection gap_fill;
    };
    const bool           tango          = this->object_config->wall_generator.value == PerimeterGeneratorType::Tango;
    TangoWallsParams     tango_params   = tango ? make_tango_params(*this) : TangoWallsParams();
    // The filament of these walls prints gap fill.
    const bool           inner_gap_fill = this->config->wall_loops > 1;
    const Flow          &gap_fill_flow  = inner_gap_fill ? this->perimeter_flow : this->ext_perimeter_flow;
    // Strips between the innermost walls narrower than this get gap fill instead of infill.
    const coord_t        max_gap_fill = tango && this->object_config->tango_fill_narrow_spaces == TangoNarrowSpaces::Walls ?
                                        max_tango_gap_fill_spacing(this->object_config->tango_max_gap_fill_width, gap_fill_flow) : 0;
    const size_t         outer_wall_extruder = get_extruder_index(*print_config, this->config->outer_wall_filament_id - 1);
    const bool           has_gap_fill = tango && this->config->gap_infill_speed.get_at(outer_wall_extruder) > 0;
    if (has_gap_fill)
        tango_params.max_gap = std::max(coord_t(solid_infill_spacing * (1. - INSET_OVERLAP_TOLERANCE)), max_gap_fill);
    // Tango rounds the widths, so walls that touch can seem a few microns apart.
    const double         touch_slack = tango ? scaled<double>(0.01) + tango_params.outer_wall_clearance : 0.;
    // outer: whether the first wall is the outer one. later_walls: how many another call generates inside these.
    const auto generate_walls = [&](const Polygons &outline, bool outer, int count, coord_t outer_wall_inset, const Arachne::WallToolPathsParams &params, int later_walls = 0) {
        VariableWidthWalls out;
        if (tango) {
            TangoWallsParams walls_params = tango_params;
            if (! outer) {
                walls_params.outer                = walls_params.inner;
                walls_params.outer_wall_clearance = 0;
                if (walls_params.outer_wall_width == TangoOuterWallWidth::Fixed)
                    walls_params.outer_wall_width = TangoOuterWallWidth::Steady;
                // As for gap fill, which these strips would get if all walls were generated together.
                walls_params.min_feature = walls_params.min_step = walls_params.inner.min;
            }
            walls_params.wall_count  = size_t(std::max(count, 0));
            walls_params.later_walls = size_t(later_walls);
            TangoWalls tango_walls = generate_tango_walls(union_ex(outline), walls_params);
            out.walls          = std::move(tango_walls.walls);
            out.inner_contour  = to_polygons(tango_walls.inner_area);
            out.gaps           = std::move(tango_walls.gaps);
        } else {
            Arachne::WallToolPaths tool_paths(outline, outer ? ext_perimeter_spacing : perimeter_spacing, perimeter_spacing, coord_t(count),
                                              outer_wall_inset, layer_height, params);
            out.walls         = tool_paths.getToolPaths();
            out.inner_contour = tool_paths.getInnerContour();
        }
        return out;
    };
    std::vector<ArachneSurfaceResult> results(all_surfaces.size());
    tbb::parallel_for(tbb::blocked_range<size_t>(0, all_surfaces.size()), [&](const tbb::blocked_range<size_t> &range) {
      for (size_t surface_idx = range.begin(); surface_idx < range.end(); ++surface_idx) {
        const Surface        &surface = all_surfaces[surface_idx];
        ArachneSurfaceResult &result  = results[surface_idx];
            coord_t bead_width_0 = ext_perimeter_spacing;
            // detect how many perimeters must be generated for this island
            int loop_number = this->config->wall_loops + surface.extra_perimeters - 1; // 0-indexed loops
            int sparse_infill_density = this->config->sparse_infill_density.value;
            if (this->config->alternate_extra_wall && this->layer_id % 2 == 1 && !m_spiral_vase && sparse_infill_density > 0) // add alternating extra wall
                loop_number++;

            // Set the bottommost layer to be one wall
            const bool is_bottom_layer = (this->layer_id == object_config->raft_layers) ? true : false;
            if (is_bottom_layer && only_one_wall_first_layer)
                loop_number = 0;

            // Orca: set the topmost layer to be one wall according to the config
            const bool is_topmost_layer = (this->upper_slices == nullptr) ? true : false;
            if (is_topmost_layer && loop_number > 0 && only_one_wall_top)
                loop_number = 0;
        
            auto apply_precise_outer_wall = config->precise_outer_wall && config->wall_sequence == WallSequence::InnerOuter;
            // Tango keeps the inner walls away instead, as two outer walls that meet need no space between them.
            const bool inset_outer_wall = apply_precise_outer_wall && ! tango;
            // Orca: properly adjust offset for the outer wall if precise_outer_wall is enabled.
            ExPolygons last = offset_ex(surface.expolygon.simplify_p(surface_simplify_resolution),
                           inset_outer_wall? -float(ext_perimeter_width - ext_perimeter_spacing )
                                                     : -float(ext_perimeter_width / 2. - ext_perimeter_spacing / 2.));
        
            Arachne::WallToolPathsParams input_params = Arachne::make_paths_params(this->layer_id, *object_config, *print_config);
            // Set params is_top_or_bottom_layer for adjusting short-wall removal sensitivity.
            input_params.is_top_or_bottom_layer = (is_bottom_layer || is_topmost_layer) ? true : false;

            coord_t wall_0_inset = 0;
            if (inset_outer_wall)
               wall_0_inset = -coord_t(ext_perimeter_width / 2 - ext_perimeter_spacing / 2);

            //PS: One wall top surface for Arachne
            ExPolygons top_expolygons;
            // ORCA: only_one_wall_bottom, the bottom surface counterpart.
            ExPolygons bottom_expolygons;

            const coord_t perimeter_width = this->perimeter_flow.scaled_width();

            // Filter out areas that are too thin and expand top surface polygons a bit to hide the wall line.
            // ORCA: skip if the top surface area is smaller than "min_width_top_surface"
            const float top_surface_min_width = std::max<float>(float(ext_perimeter_spacing) / 4.f + scaled<float>(0.00001), float(scale_(config->min_width_top_surface.get_abs_value(unscale_(perimeter_width)))) / 4.f);

            // ORCA: filtered as the top ones below, but bridges count, and grown by half a wall: the cut below then takes the
            // wall straddling the edge, which would keep the fill off the support, and not the one behind it.
            auto get_bottom_expolygons = [&](const ExPolygons &contour) {
                const BoundingBox contour_bbox = get_extents(contour).inflated(SCALED_EPSILON);
                ExPolygons bottom = diff_ex(contour, ClipperUtils::clip_clipper_polygons_with_subject_bbox(*lower_slices, contour_bbox));
                if (bottom.empty())
                    return bottom;
                bottom = offset2_ex(bottom, -top_surface_min_width, top_surface_min_width + float(perimeter_width) / 2.f);
                return intersection_ex(bottom, contour);
            };
            // ORCA: islands without a bottom surface skip the second wall pass.
            const bool one_wall_top    = only_one_wall_top && upper_slices != nullptr;
            const bool one_wall_bottom = only_one_wall_bottom && loop_number > 0 && ! get_bottom_expolygons(last).empty();

            // Calculate how many inner loops remain when TopSurfaces is selected.
            const int inner_loop_number = (one_wall_top || one_wall_bottom) ? loop_number - 1 : -1;

            // Set one perimeter when TopSurfaces is selected.
            if ((only_one_wall_top || one_wall_bottom) && loop_number > 0)
                loop_number = 0;

            Arachne::WallToolPathsParams input_params_tmp = input_params;
            // These walls are all the island prints, so keep their last line however short. The inner walls generated
            // below use input_params: they sit inside an outer wall that is already printed.
            input_params_tmp.keep_last_printed_line = true;

            Polygons   last_p = to_polygons(last);
            VariableWidthWalls first_walls = generate_walls(last_p, true, loop_number + 1, wall_0_inset, input_params_tmp, inner_loop_number + 1);
            std::vector<Arachne::VariableWidthLines>   perimeters = std::move(first_walls.walls);
            ExPolygons  infill_contour = union_ex(first_walls.inner_contour);
            ExPolygons  gaps           = std::move(first_walls.gaps);

            // Check if there are some remaining perimeters to generate (the number of perimeters
            // is greater than one together with enabled the single perimeter on top surface feature).
            if (inner_loop_number >= 0) {
                // Get top ExPolygons from the given contour. uncovered reports whether the upper layer leaves any of the
                // contour uncovered, before bridges and too thin areas are filtered out.
                auto get_top_expolygons = [&](const ExPolygons &contour, bool &uncovered) {
                    uncovered = false;
                    if (! one_wall_top)
                        return ExPolygons();
                    // Contour bounding box.
                    BoundingBox contour_bbox = get_extents(contour);
                    contour_bbox.offset(SCALED_EPSILON);

                    Polygons upper_slices_clipped;
                    if (object_config->interface_shells) {
                        auto upper_slicer_same_region = to_expolygons(this->upper_slices_same_region->surfaces);
                        upper_slices_clipped = ClipperUtils::clip_clipper_polygons_with_subject_bbox(upper_slicer_same_region, contour_bbox);
                    } else
                        upper_slices_clipped = ClipperUtils::clip_clipper_polygons_with_subject_bbox(*upper_slices, contour_bbox);

                    ExPolygons top = diff_ex(contour, upper_slices_clipped);
                    uncovered      = !top.empty();
                    if (top.empty())
                        return top;

                    if (lower_slices != nullptr) {
                        const float      bridge_offset          = float(std::max<coord_t>(ext_perimeter_spacing, perimeter_width));
                        const Polygons   lower_slices_clipped   = ClipperUtils::clip_clipper_polygons_with_subject_bbox(*lower_slices, contour_bbox);
                        const ExPolygons current_slices_bridges = offset_ex(diff_ex(top, lower_slices_clipped), bridge_offset);

                        // Remove bridges from top surface polygons.
                        top = diff_ex(top, current_slices_bridges);
                    }

                    // Shrink the polygon to remove the small areas, then expand it back out plus a maragin to hide the wall line a little.
                    // ORCA: Expand the polygon with half the perimeter width in addition to the contracted amount,
                    // not the full perimeter width as PS does, to enable thin lettering to print on the top surface without nozzle collisions
                    // due to thin lines being generated
                    top = offset2_ex(top, -top_surface_min_width, top_surface_min_width + float(perimeter_width * 0.85));

                    // Get final top ExPolygons (bridges were excluded above, so they stay walled).
                    return intersection_ex(top, contour);
                };

                // Walls with the full count, as generated when the single perimeter feature is disabled. Generated on first use.
                std::vector<Arachne::VariableWidthLines> full_perimeters;
                Polygons                                 full_inner_contour;
                ExPolygons                               full_gaps;
                bool                                     full_perimeters_generated = false;
                auto generate_full_perimeters = [&]() {
                    if (full_perimeters_generated)
                        return;
                    VariableWidthWalls full_walls = generate_walls(last_p, true, inner_loop_number + 2, wall_0_inset, input_params_tmp);
                    full_perimeters           = std::move(full_walls.walls);
                    full_inner_contour        = std::move(full_walls.inner_contour);
                    full_gaps                 = std::move(full_walls.gaps);
                    full_perimeters_generated = true;
                };

                // ORCA: the single wall pass allows Arachne 2 beads across a wall, so it fills a wall narrower than 3 outer wall
                // widths by widening both, where the full pass adds a middle bead. Over the top surface that is the intent;
                // anywhere else it leaves no room for the inner walls. When the single wall pass's outer walls run away from
                // the full pass's outside the top surface, take the full pass's outer walls and the area inside them instead.
                // Walls closer than outer_wall_tolerance count as the same wall: a widened bead's centerline moves by half
                // the width added, and only beads widened by more than twice the tolerance are looked for.
                const coord_t outer_wall_tolerance = bead_width_0 / 10;
                if (widest_bead(perimeters) > bead_width_0 + 2 * outer_wall_tolerance) {
                    // The single wall pass's inner contour where it widens no bead: inside nominal width outer walls.
                    const ExPolygons nominal_infill_contour = offset_ex(last, -float(bead_width_0 + wall_0_inset));
                    bool             nominal_uncovered      = false;
                    ExPolygons       one_wall_surfaces      = get_top_expolygons(nominal_infill_contour, nominal_uncovered);
                    if (one_wall_bottom) {
                        ExPolygons nominal_bottom = get_bottom_expolygons(nominal_infill_contour);
                        nominal_uncovered |= ! nominal_bottom.empty();
                        append(one_wall_surfaces, std::move(nominal_bottom));
                    }
                    // Grown by an outer wall width to take in the outer walls bordering the top or bottom surface.
                    const ExPolygons top_zone = offset_ex(one_wall_surfaces, float(bead_width_0));
                    if (nominal_uncovered) {
                        generate_full_perimeters();
                        if (! full_perimeters.empty() && ! full_perimeters.front().empty() &&
                            length_off_reference(perimeters, full_perimeters.front(), top_zone, outer_wall_tolerance) > double(perimeter_width)) {
                            perimeters     = { full_perimeters.front() };
                            infill_contour = diff_ex(nominal_infill_contour, walls_footprint(full_perimeters.front()), ApplySafetyOffset::Yes);
                        }
                    }
                }

                bool uncovered = false;
                top_expolygons = get_top_expolygons(infill_contour, uncovered);
                if (one_wall_bottom)
                    bottom_expolygons = get_bottom_expolygons(infill_contour);

                if (uncovered || ! bottom_expolygons.empty()) {
                    // ORCA: onion the real region (inside the outer wall) so the remaining walls follow the actual
                    // geometry, then cut away the parts over the top surface. Re-onioning the non-top complement
                    // instead - the fallback when there is no top fill - walls the top/non-top interface and rings
                    // top-surface islands with inner walls that don't exist when the feature is disabled. Bottom
                    // surfaces always have a fill to take the walls' place.
                    const bool     clip_walls_over_top = top_fill_replaces_inner_walls(*this->config);
                    const bool     reroute_over_top    = uncovered && ! clip_walls_over_top;
                    const Polygons inner_region        = to_polygons(offset_ex(reroute_over_top ? diff_ex(infill_contour, top_expolygons)
                                                                                                : infill_contour,
                                                                              wall_0_inset));
                    VariableWidthWalls inner_walls = generate_walls(inner_region, false, inner_loop_number + 1, 0, input_params);
                    std::vector<Arachne::VariableWidthLines> inner_perimeters = std::move(inner_walls.walls);
                    append(gaps, std::move(inner_walls.gaps));

                    // A wall cut for a bottom surface can reach past it; the fill takes all it leaves.
                    Polygons walls_before_bottom;
                    if (! bottom_expolygons.empty())
                        for (const Arachne::VariableWidthLines &walls : inner_perimeters)
                            append(walls_before_bottom, walls_footprint(walls));
                    if (clip_walls_over_top || ! bottom_expolygons.empty()) {
                        const ExPolygons cut_region = ! clip_walls_over_top     ? bottom_expolygons :
                                                      bottom_expolygons.empty() ? top_expolygons :
                                                                                  union_ex(top_expolygons, bottom_expolygons);
                        Polygons kept_over_top;
                        clip_inner_walls_over_top(inner_perimeters, cut_region, perimeter_width, kept_over_top);
                        // Route the top and bottom fills around the walls kept despite grazing them.
                        if (! kept_over_top.empty()) {
                            top_expolygons    = diff_ex(top_expolygons, kept_over_top);
                            bottom_expolygons = diff_ex(bottom_expolygons, kept_over_top);
                        }
                    }

                    // Recalculate indexes of inner perimeters before merging them: they come after the single outer wall.
                    if (!perimeters.empty())
                        for (Arachne::VariableWidthLines &inner_perimeter : inner_perimeters)
                            for (Arachne::ExtrusionLine &el : inner_perimeter)
                                ++el.inset_idx;
                    // The not-top region also starts walls at the top surface boundary, numbered from there.
                    if (reroute_over_top && perimeters.size() == 1)
                        renumber_inner_walls_by_depth(perimeters.front(), inner_perimeters,
                                                      apply_precise_outer_wall ? ext_perimeter_spacing + perimeter_spacing / 2
                                                                               : (ext_perimeter_spacing + perimeter_spacing) / 2,
                                                      perimeter_spacing, touch_slack);

                    perimeters.insert(perimeters.end(), inner_perimeters.begin(), inner_perimeters.end());
                    infill_contour = union_ex(top_expolygons, inner_walls.inner_contour);
                    if (! bottom_expolygons.empty())
                        infill_contour = union_ex(infill_contour, bottom_expolygons);
                    if (! walls_before_bottom.empty()) {
                        Polygons walls_after;
                        for (const Arachne::VariableWidthLines &walls : inner_perimeters)
                            append(walls_after, walls_footprint(walls));
                        infill_contour = union_ex(infill_contour, intersection_ex(diff_ex(walls_before_bottom, walls_after),
                                                                                  offset(bottom_expolygons, float(perimeter_width))));
                    }
                } else {
                    // There is no top or bottom surface ExPolygon, so use the walls generated like when the single
                    // perimeter feature is disabled.
                    generate_full_perimeters();
                    perimeters     = std::move(full_perimeters);
                    infill_contour = union_ex(full_inner_contour);
                    gaps           = std::move(full_gaps);
                }
            }
            //PS

            // ORCA: more Tango inner walls can fill the rooms too small for infill.
            if (tango && this->object_config->tango_small_areas == TangoSmallAreas::Walls && ! perimeters.empty()) {
                ExPolygons rooms;
                if (tango_params.min_infill_area > 0. && this->config->wall_loops > 1 && upper_slices != nullptr && lower_slices != nullptr)
                    rooms = tango_small_rooms(infill_contour, tango_params);
                if (! rooms.empty()) {
                    // Except at the top and bottom of the part, and on top of sparse infill.
                    const float       depth      = 0.5f * float(ext_perimeter_width + ext_perimeter_spacing) + float(this->config->wall_loops - 1) * float(perimeter_spacing);
                    const BoundingBox bbox       = get_extents(last).inflated(coord_t(depth) + SCALED_EPSILON);
                    const Polygons    lower      = ClipperUtils::clip_clipper_polygons_with_subject_bbox(*lower_slices, bbox);
                    ExPolygons        for_infill = tango_infill_rooms(offset_ex(lower, -depth), tango_params);
                    append(for_infill, diff_ex(rooms, lower));
                    append(for_infill, diff_ex(rooms, ClipperUtils::clip_clipper_polygons_with_subject_bbox(*upper_slices, bbox)));
                    append(for_infill, top_expolygons);
                    append(for_infill, bottom_expolygons);
                    rooms.erase(std::remove_if(rooms.begin(), rooms.end(), [&](const ExPolygon &room) {
                        return ! opening_ex(intersection_ex(ExPolygons{ room }, for_infill), 0.1f * float(ext_perimeter_width)).empty(); }), rooms.end());
                }
                if (! rooms.empty()) {
                    VariableWidthWalls room_walls = generate_walls(to_polygons(rooms), false, 100, 0, input_params);
                    infill_contour = diff_ex(infill_contour, rooms);
                    append(gaps, std::move(room_walls.gaps));
                    append(gaps, union_ex(room_walls.inner_contour));
                    for (Arachne::VariableWidthLines &walls : room_walls.walls) {
                        // A short line is not worth the travel move.
                        walls.erase(std::remove_if(walls.begin(), walls.end(), [&](const Arachne::ExtrusionLine &wall) {
                            return ! wall.is_closed && wall.getLength() < 3 * perimeter_spacing; }), walls.end());
                        for (Arachne::ExtrusionLine &wall : walls)
                            wall.inset_idx += perimeters.size();
                    }
                    append(perimeters, std::move(room_walls.walls));
                }
            }

            if (tango)
                shape_inner_corners(perimeters, infill_contour, gaps, last,
                                    { this->object_config->tango_corner_type, this->object_config->tango_corner_walls == TangoCornerWalls::All, print_config->resolution,
                                      scaled<double>(this->object_config->tango_corner_infill_depth.get_abs_value(this->perimeter_flow.nozzle_diameter())) },
                                    tango_params);

            if (tango)
                straighten_steps(perimeters);

            // ORCA: Tango prints no inner wall shorter than this on its own beside a longer one.
            const double min_length = tango ? scaled<double>(this->object_config->tango_min_inner_wall_length.get_abs_value(this->perimeter_flow.nozzle_diameter())) : 0.;
            if (min_length > 0. && ! perimeters.empty()) {
                if (this->object_config->tango_short_inner_walls == TangoShortWalls::Remove && lower_slices != nullptr && upper_slices != nullptr)
                    remove_short_inner_walls(perimeters, infill_contour, min_length, perimeter_spacing, *lower_slices, *upper_slices);
                join_short_walls(perimeters, min_length);
            }
            if (tango)
                join_pinched_walls(perimeters);

            loop_number = int(perimeters.size()) - 1;

            #ifdef ARACHNE_DEBUG
            {
                static int iRun = 0;
                export_perimeters_to_svg(debug_out_path("arachne-perimeters-%d-%d.svg", layer_id, iRun++), to_polygons(last), perimeters, infill_contour);
            }
    #endif

            // All closed ExtrusionLine should have the same the first and the last point.
            // But in rare cases, Arachne produce ExtrusionLine marked as closed but without
            // equal the first and the last point.
            assert([&perimeters = std::as_const(perimeters)]() -> bool {
                for (const Arachne::VariableWidthLines& perimeter : perimeters)
                    for (const Arachne::ExtrusionLine& el : perimeter)
                        if (el.is_closed && el.junctions.front().p != el.junctions.back().p)
                            return false;
                return true;
            }());

            int start_perimeter = int(perimeters.size()) - 1;
            int end_perimeter = -1;
            int direction = -1;

    		bool is_outer_wall_first =
                	this->config->wall_sequence == WallSequence::OuterInner ||
                	this->config->wall_sequence == WallSequence::InnerOuterInner;
        
            if (layer_id == 0){ // disable inner outer inner algorithm after the first layer
            	is_outer_wall_first =
                	this->config->wall_sequence == WallSequence::OuterInner || this->outer_walls_first_for_brim();
            }
            if (is_outer_wall_first) {
                start_perimeter = 0;
                end_perimeter = int(perimeters.size());
                direction = 1;
            }

            std::vector<Arachne::ExtrusionLine*> all_extrusions;
            for (int perimeter_idx = start_perimeter; perimeter_idx != end_perimeter; perimeter_idx += direction) {
                if (perimeters[perimeter_idx].empty())
                    continue;
                for (Arachne::ExtrusionLine& wall : perimeters[perimeter_idx])
                    all_extrusions.emplace_back(&wall);
            }

            // Find topological order with constraints from extrusions_constrains.
            std::vector<size_t>              blocked(all_extrusions.size(), 0); // Value indicating how many extrusions it is blocking (preceding extrusions) an extrusion.
            std::vector<std::vector<size_t>> blocking(all_extrusions.size());   // Each extrusion contains a vector of extrusions that are blocked by this extrusion.
            std::unordered_map<const Arachne::ExtrusionLine*, size_t> map_extrusion_to_idx;
            for (size_t idx = 0; idx < all_extrusions.size(); idx++)
                map_extrusion_to_idx.emplace(all_extrusions[idx], idx);

            auto extrusions_constrains = Arachne::WallToolPaths::getRegionOrder(all_extrusions, is_outer_wall_first);
            for (auto [before, after] : extrusions_constrains) {
                auto after_it = map_extrusion_to_idx.find(after);
                ++blocked[after_it->second];
                blocking[map_extrusion_to_idx.find(before)->second].emplace_back(after_it->second);
            }

            std::vector<bool> processed(all_extrusions.size(), false);          // Indicate that the extrusion was already processed.
            Point             current_position = all_extrusions.empty() ? Point::Zero() : all_extrusions.front()->junctions.front().p; // Some starting position.
            std::vector<PerimeterGeneratorArachneExtrusion> ordered_extrusions;         // To store our result in. At the end we'll std::swap.
            ordered_extrusions.reserve(all_extrusions.size());
            // ORCA: An open Tango wall starts at its nearer end.
            const auto starts_at_back = [tango, &current_position](const Arachne::ExtrusionLine &wall) {
                return tango && ! wall.is_closed && ! wall.junctions.empty() &&
                       (wall.junctions.back().p - current_position).cast<double>().squaredNorm() <
                       (wall.junctions.front().p - current_position).cast<double>().squaredNorm();
            };

            while (ordered_extrusions.size() < all_extrusions.size()) {
                size_t best_candidate = 0;
                double best_distance_sqr = std::numeric_limits<double>::max();
                bool   is_best_closed = false;

                std::vector<size_t> available_candidates;
                for (size_t candidate = 0; candidate < all_extrusions.size(); ++candidate) {
                    if (processed[candidate] || blocked[candidate])
                        continue; // Not a valid candidate.
                    available_candidates.push_back(candidate);
                }

                std::sort(available_candidates.begin(), available_candidates.end(), [&all_extrusions](const size_t a_idx, const size_t b_idx) -> bool {
                    return all_extrusions[a_idx]->is_closed < all_extrusions[b_idx]->is_closed;
                    });

                for (const size_t candidate_path_idx : available_candidates) {
                    auto& path = all_extrusions[candidate_path_idx];

                    if (path->junctions.empty()) { // No vertices in the path. Can't find the start position then or really plan it in. Put that at the end.
                        if (best_distance_sqr == std::numeric_limits<double>::max()) {
                            best_candidate = candidate_path_idx;
                            is_best_closed = path->is_closed;
                        }
                        continue;
                    }

                    const Point candidate_position = starts_at_back(*path) ? path->junctions.back().p : path->junctions.front().p;
                    double      distance_sqr = (current_position - candidate_position).cast<double>().norm();
                    if (distance_sqr < best_distance_sqr) { // Closer than the best candidate so far.
                        if (path->is_closed || (!path->is_closed && best_distance_sqr != std::numeric_limits<double>::max()) || (!path->is_closed && !is_best_closed)) {
                            best_candidate = candidate_path_idx;
                            best_distance_sqr = distance_sqr;
                            is_best_closed = path->is_closed;
                        }
                    }
                }

                auto& best_path = all_extrusions[best_candidate];
                if (starts_at_back(*best_path))
                    std::reverse(best_path->junctions.begin(), best_path->junctions.end());
                ordered_extrusions.push_back({ best_path, best_path->is_contour() });
                processed[best_candidate] = true;
                for (size_t unlocked_idx : blocking[best_candidate])
                    blocked[unlocked_idx]--;

                if (!best_path->junctions.empty()) { //If all paths were empty, the best path is still empty. We don't upate the current position then.
                    if (best_path->is_closed)
                        current_position = best_path->junctions[0].p; //We end where we started.
                    else
                        current_position = best_path->junctions.back().p; //Pick the other end from where we started.
                }
            }

           // printf("New Layer: Layer ID %d\n",layer_id); //debug - new layer
            if (this->config->wall_sequence == WallSequence::InnerOuterInner && layer_id > 0) { // only enable inner outer inner algorithm after first layer
                if (ordered_extrusions.size() > 2) { // 3 walls minimum needed to do inner outer inner ordering
                    int position = 0; // index to run the re-ordering for multiple external perimeters in a single island.
                    int arr_i, arr_j = 0;    // indexes to run through the walls in the for loops
                    int outer, first_internal, second_internal, max_internal, current_perimeter; // allocate index values
                
                    // To address any remaining scenarios where the outer perimeter contour is not first on the list as arachne sometimes reorders the perimeters when clustering
                    // for OI mode that is used the basis for IOI
                    bringContoursToFront(ordered_extrusions);
                    std::vector<PerimeterGeneratorArachneExtrusion> reordered_extrusions;
                
                    // Debug statement to print spacing values:
                    //printf("External threshold - Ext perimeter: %d Ext spacing: %d Int perimeter: %d Int spacing: %d\n", this->ext_perimeter_flow.scaled_width(),this->ext_perimeter_flow.scaled_spacing(),this->perimeter_flow.scaled_width(), this->perimeter_flow.scaled_spacing());

                    // Get searching thresholds. For an external perimeter we take the external perimeter spacing/2 plus the internal perimeter spacing/2 and expand by the factor
                    // rounding errors. When precise wall is enabled, the external perimeter full spacing is used.
                    coord_t threshold_external = (apply_precise_outer_wall)
                        // Precise outer wall: use the full external spacing
                        ? ( this->ext_perimeter_flow.scaled_spacing()
                            + this->perimeter_flow.scaled_spacing()/2.0 )
                        // Normal: half ext spacing plus half int spacing
                        : ( this->ext_perimeter_flow.scaled_spacing()/2.0
                            + this->perimeter_flow.scaled_spacing()/2.0 );
                
                    // For the intenal perimeter threshold, the distance is the internal perimeter spacing expanded by the factor to cover rounding errors.
                    coord_t threshold_internal = this->perimeter_flow.scaled_spacing();
                
                    // Re-order extrusions based on distance
                    // Alorithm will aggresively optimise for the appearance of the outermost perimeter
                    ordered_extrusions = reorderPerimetersByProximity(ordered_extrusions,threshold_external, threshold_internal, touch_slack);
                    reordered_extrusions = ordered_extrusions; // copy them into the reordered extrusions vector to allow for IOI operations to be performed below without altering the base ordered extrusions list.
                
                    // Now start the sandwich mode wall re-ordering using the reordered_extrusions as the basis
                    // scan to find the external perimeter, first internal, second internal and last perimeter in the island.
                    // We then advance the position index to move to the second island and continue until there are no more
                    // perimeters left.
                    while (position < reordered_extrusions.size()) {
                        outer = first_internal = second_internal = current_perimeter = -1; // initialise all index values to -1
                        max_internal = reordered_extrusions.size()-1; // initialise the maximum internal perimeter to the last perimeter on the extrusion list
                        // run through the walls to get the index values that need re-ordering until the first one for each
                        // is found. Start at "position" index to enable the for loop to iterate for multiple external
                        // perimeters in a single island
                        // printf("Reorder Loop. Position %d, extrusion list size: %d, Outer index %d, inner index %d, second inner index %d\n", position, reordered_extrusions.size(),outer,first_internal,second_internal);
                        for (arr_i = position; arr_i < reordered_extrusions.size(); ++arr_i) {
                            // printf("Perimeter: extrusion inset index %d, ordered extrusions array position %d\n",reordered_extrusions[arr_i].extrusion->inset_idx, arr_i);
                            switch (reordered_extrusions[arr_i].extrusion->inset_idx) {
                                case 0: // external perimeter
                                    if (outer == -1)
                                        outer = arr_i;
                                    break;
                                case 1: // first internal wall
                                    if (first_internal==-1 && arr_i>outer && outer!=-1){
                                        first_internal = arr_i;
                                    }
                                    break;
                                case 2: // second internal wall
                                    if (second_internal == -1 && arr_i > first_internal && outer!=-1){
                                        second_internal = arr_i;
                                    }
                                    break;
                            }
                            if(outer >-1 && first_internal>-1 && reordered_extrusions[arr_i].extrusion->inset_idx == 0){  // found a new external perimeter after we've found at least a first internal perimeter to re-order.
                                                                                                                          // This means we entered a new island.
                                arr_i=arr_i-1; //step back one perimeter
                                max_internal = arr_i; // new maximum internal perimeter is now this as we have found a new external perimeter, hence a new island.
                                break; // exit the for loop
                            }
                        }
                    
                        // printf("Layer ID %d, Outer index %d, inner index %d, second inner index %d, maximum internal perimeter %d \n",layer_id,outer,first_internal,second_internal, max_internal);
                        if (outer > -1 && first_internal > -1 && second_internal > -1) { // found all three perimeters to re-order? If not the perimeters will be processed outside in.
                            std::vector<PerimeterGeneratorArachneExtrusion> inner_outer_extrusions; // temporary array to hold extrusions for reordering
                            inner_outer_extrusions.resize(max_internal - position + 1); // reserve array containing the number of perimeters before a new island. Variables are array indexes hence need to add +1 to convert to position allocations
                            // printf("Allocated array size %d, max_internal index %d, start position index %d \n",max_internal-position+1,max_internal,position);
                        
                            for (arr_j = max_internal; arr_j >=position; --arr_j){ // go inside out towards the external perimeter (perimeters in reverse order) and store all internal perimeters until the first one identified with inset index 2
                                if(arr_j >= second_internal){
                                    //printf("Inside out loop: Mapped perimeter index %d to array position %d\n", arr_j, max_internal-arr_j);
                                    inner_outer_extrusions[max_internal-arr_j] = reordered_extrusions[arr_j];
                                    current_perimeter++; 
                                }
                            }
                        
                            for (arr_j = position; arr_j < second_internal; ++arr_j){ // go outside in and map the remaining perimeters (external and first internal wall(s)) using the outside in wall order
                                // printf("Outside in loop: Mapped perimeter index %d to array position %d\n", arr_j, current_perimeter+1);
                                inner_outer_extrusions[++current_perimeter] = reordered_extrusions[arr_j];
                            }
                        
                            for(arr_j = position; arr_j <= max_internal; ++arr_j) // replace perimeter array with the new re-ordered array
                                ordered_extrusions[arr_j] = inner_outer_extrusions[arr_j-position];
                        }
                        // go to the next perimeter from the current position to continue scanning for external walls in the same island
                        position = arr_i + 1;
                    }
                }
            }
        
            bool steep_overhang_contour = false;
            bool steep_overhang_hole    = false;
            if (!config->overhang_reverse) {
                // Skip steep overhang detection no reverse is specified
                steep_overhang_contour = true;
                steep_overhang_hole    = true;
            }
            if (ExtrusionEntityCollection extrusion_coll = traverse_extrusions(*this, ordered_extrusions, steep_overhang_contour, steep_overhang_hole); !extrusion_coll.empty()) {
                if (config->overhang_reverse) {
                    reorient_perimeters(extrusion_coll, steep_overhang_contour, steep_overhang_hole,
                                        this->config->overhang_reverse_internal_only);
                }
                defer_unsupported_loops(*this, extrusion_coll);
                result.loops     = std::move(extrusion_coll);
                result.has_loops = true;
            }

            const coord_t spacing = (perimeters.size() == 1) ? ext_perimeter_spacing2 : perimeter_spacing;

            const ExPolygons unwalled = infill_contour;
            if (offset_ex(infill_contour, -float(spacing / 2.)).empty())
                infill_contour.clear(); // Infill region is too small, so let's filter it out.

            // create one more offset to be used as boundary for fill
            // we offset by half the perimeter spacing (to get to the actual infill boundary)
            // and then we offset back and forth by half the infill spacing to only consider the
            // non-collapsing regions
            coord_t inset =
                (loop_number < 0) ? 0 :
                (loop_number == 0) ?
                // one loop
                ext_perimeter_spacing :
                // two or more loops?
                perimeter_spacing;
            coord_t top_inset = inset;
        
            top_inset = coord_t(scale_(this->config->top_bottom_infill_wall_overlap.get_abs_value(unscale<double>(inset))));
            if(is_topmost_layer || is_bottom_layer)
                inset = coord_t(scale_(this->config->top_bottom_infill_wall_overlap.get_abs_value(unscale<double>(inset))));
            else
                inset = coord_t(scale_(this->config->infill_wall_overlap.get_abs_value(unscale<double>(inset))));
        
            // simplify infill contours according to resolution
            Polygons pp;
            for (ExPolygon& ex : infill_contour)
                ex.simplify_p(m_scaled_resolution, &pp);
            ExPolygons not_filled_exp = union_ex(pp);
            // collapse too narrow infill areas
            coord_t       min_perimeter_infill_spacing = coord_t(solid_infill_spacing * (1. - INSET_OVERLAP_TOLERANCE));
            const bool    fill_gaps = has_gap_fill && ! perimeters.empty();
            // ORCA: sparse infill may leave a strip that one line can close empty. Top and bottom surfaces have a limit of their own.
            ExPolygons    surface_strips;
            coord_t       min_surface_infill_spacing = min_perimeter_infill_spacing;
            if (fill_gaps) {
                min_surface_infill_spacing   = std::max(min_perimeter_infill_spacing,
                                                        max_tango_gap_fill_spacing(this->object_config->tango_max_surface_gap_fill_width, gap_fill_flow));
                min_perimeter_infill_spacing = std::max(min_perimeter_infill_spacing, max_gap_fill);
                surface_strips = strips_on_surfaces(*this, not_filled_exp, std::min(min_perimeter_infill_spacing, min_surface_infill_spacing),
                                                    std::max(min_perimeter_infill_spacing, min_surface_infill_spacing));
            }
            const bool    strips_get_infill = min_surface_infill_spacing < min_perimeter_infill_spacing;

            ExPolygons infill_exp = offset2_ex(
                not_filled_exp,
                float(-min_perimeter_infill_spacing / 2.),
                float(inset + min_perimeter_infill_spacing / 2.));
            // append infill areas to fill_surfaces
            if (!top_expolygons.empty()) {
                infill_exp = union_ex(infill_exp, offset_ex(top_expolygons, double(top_inset)));
            }
            if (!bottom_expolygons.empty())
                infill_exp = union_ex(infill_exp, offset_ex(bottom_expolygons, double(top_inset)));
            if (! surface_strips.empty())
                infill_exp = strips_get_infill ? union_ex(infill_exp, offset_ex(surface_strips, float(top_inset))) :
                                                 diff_ex(infill_exp, offset_ex(surface_strips, float(inset)));
            result.infill = std::move(infill_exp);

            // BBS: get the no-overlap infill expolygons
            {
                ExPolygons polyWithoutOverlap;
                polyWithoutOverlap = offset2_ex(
                    not_filled_exp,
                    float(-min_perimeter_infill_spacing / 2.),
                    float(+min_perimeter_infill_spacing / 2.));
                if (!top_expolygons.empty())
                    polyWithoutOverlap = union_ex(polyWithoutOverlap, top_expolygons);
                if (!bottom_expolygons.empty())
                    polyWithoutOverlap = union_ex(polyWithoutOverlap, bottom_expolygons);
                if (! surface_strips.empty())
                    polyWithoutOverlap = strips_get_infill ? union_ex(polyWithoutOverlap, surface_strips) : diff_ex(polyWithoutOverlap, surface_strips);
                result.no_overlap = std::move(polyWithoutOverlap);
            }

            // ORCA: Tango leaves to gap fill what no wall may be wide enough to close.
            if (fill_gaps) {
                // Gap fill keeps to the width limits of the walls.
                const coord_t                 spacing = gap_fill_flow.scaled_spacing();
                const TangoWallsParams::Width limits  = { spacing, (inner_gap_fill ? tango_params.inner : tango_params.outer).min,
                                                          2 * spacing };
                ThickPolylines                gap_lines;
                const auto                    fill    = [&result, &gap_lines](const ExPolygons &areas, const TangoWallsParams::Width &widths, bool even) {
                    for (const ExPolygon &gap : opening_ex(diff_ex(areas, result.no_overlap, ApplySafetyOffset::Yes), 0.5f * float(widths.min)))
                        append(gap_lines, tango_gap_lines(gap, widths, even));
                };
                if (tango_params.outer_wall_width == TangoOuterWallWidth::Fixed) {
                    // The outer walls do not close thin slits between them, so these get lines as thin as with Classic.
                    fill(gaps, { spacing, coord_t(0.2 * (1. - INSET_OVERLAP_TOLERANCE) * gap_fill_flow.scaled_width()), 2 * spacing }, true);
                    gaps = unwalled;
                } else
                    append(gaps, unwalled);
                fill(gaps, limits, false);
                gap_lines.erase(std::remove_if(gap_lines.begin(), gap_lines.end(), [this](const ThickPolyline &line) {
                    return line.length() < scale_(config->filter_out_gap_fill.value); }), gap_lines.end());
                variable_width(gap_lines, erGapFill, this->solid_infill_flow, result.gap_fill.entities);
            }
      }
    });
    for (size_t surface_idx = 0; surface_idx < results.size(); ++surface_idx) {
        ArachneSurfaceResult &result = results[surface_idx];
        if (result.has_loops)
            // Moved, not copied: append(const ExtrusionEntity &) clones the whole wall tree of the island.
            this->loops->append(std::move(result.loops));
        this->fill_surfaces->append(result.infill, stInternal);
        apply_extra_perimeters(result.infill, all_surfaces[surface_idx].expolygon);
        append(*this->fill_no_overlap, std::move(result.no_overlap));
        if (! result.gap_fill.empty())
            this->gap_fill->append(std::move(result.gap_fill.entities));
    }
}

bool PerimeterGeneratorLoop::is_internal_contour() const
{
    // An internal contour is a contour containing no other contours
    if (! this->is_contour)
        return false;
    for (const PerimeterGeneratorLoop &loop : this->children)
        if (loop.is_contour)
            return false;
    return true;
}

// ORCA: Arachne and Tango drop features below a size of their own, classic builds nothing thinner than a third of the
// nozzle. All describe the layer below, a union of regions sharing neither nozzle nor generator, so every
// ambiguity resolves low: it may keep a sliver that was never printed, but it never drops one that was.
ExPolygons PerimeterGenerator::printable_slices(const ExPolygons &slices) const
{
    const double min_nozzle = *std::min_element(print_config->nozzle_diameter.values.begin(), print_config->nozzle_diameter.values.end());
    double       min_width  = min_nozzle / 3.;
    if (has_variable_width_walls(object_config->wall_generator.value)) {
        const double min_feature_size = object_config->wall_generator.value == PerimeterGeneratorType::Tango ?
                                            object_config->tango_min_feature_size.get_abs_value(min_nozzle) :
                                            Arachne::make_paths_params(layer_id, *object_config, *print_config).min_feature_size;
        // Spiral vase can put a classic layer under one of these, so there both limits apply.
        min_width = print_config->spiral_mode ? std::min(min_width, min_feature_size) : min_feature_size;
    }
    return min_width > EPSILON ? opening_ex(slices, float(scale_(min_width / 2.))) : slices;
}

bool PerimeterGenerator::outer_walls_first_for_brim() const
{
    return layer_id == 0 && brim_puts_outer_walls_first(object_config->brim_type.value, object_config->brim_width.value);
}

bool brim_puts_outer_walls_first(BrimType brim_type, double brim_width)
{
    return brim_width > 0 && (brim_type == btOuterOnly || brim_type == btOuterAndInner || brim_type == btLeadingEdgeOnly);
}

std::vector<Polygons> PerimeterGenerator::generate_lower_polygons_series(float width)
{
    float nozzle_diameter = print_config->nozzle_diameter.get_at(config->outer_wall_filament_id - 1);
    float start_offset = -0.5 * width;
    float end_offset = 0.5 * nozzle_diameter;

    assert(overhang_sampling_number >= 3);
    // generate offsets
    std::vector<float> offset_series;
    offset_series.reserve(2);

     offset_series.push_back(start_offset + 0.5 * (end_offset - start_offset) / (overhang_sampling_number - 1));
     offset_series.push_back(end_offset);
    std::vector<Polygons> lower_polygons_series;
    if (this->lower_slices == NULL) {
        return lower_polygons_series;
    }

    // offset expolygon to generate series of polygons
    for (int i = 0; i < offset_series.size(); i++) {
        lower_polygons_series.emplace_back(offset(*this->lower_slices, float(scale_(offset_series[i]))));
    }
    return lower_polygons_series;
}

}
