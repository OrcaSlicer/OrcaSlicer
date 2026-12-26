#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../Surface.hpp"
#include "../VariableWidth.hpp"
#include "Algorithm/LineSplit.hpp"
#include "Arachne/WallToolPaths.hpp"

#include "FillConcentric.hpp"
#include "libslic3r/Fill/FillBase.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Arachne/utils/ExtrusionJunction.hpp"
#include "libslic3r/Arachne/utils/ExtrusionLine.hpp"
#include "FillCornerSmoothing.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Polygon.hpp"
#include <algorithm>
#include "libslic3r/PrintConfig.hpp"
#include <cstddef>
#include <cassert>
#include <cmath>
#include <limits>
#include <libslic3r/ShortestPath.hpp>
#include <tuple>
#include <utility>
#include <vector>
#include "libslic3r/AABBTreeLines.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Utils.hpp"

namespace Slic3r {

ExPolygons concentric_outline(const ExPolygons &surface, coord_t width)
{
    // Walls round the corners of a hole by about their own width, and shrinking the surface back squares them.
    const float      reach   = 3.f * width;
    const ExPolygons squared = intersection_ex(surface, offset2_ex(surface, reach, -reach));
    // Every loop would repeat a notch in the edge, so fill those less than half a line deep.
    const ExPolygons core    = opening_ex(squared, 0.45f * width);
    const ExPolygons closed  = offset_ex(offset_ex(core, reach, jtRound, 0.02 * width), -reach);
    ExPolygons       outline = union_ex(squared, intersection_ex(closed, offset_ex(core, 0.5f * width)));
    for (ExPolygon &ex : outline)
        ex.douglas_peucker(0.04 * width);
    return outline;
}

coord_t concentric_spacing(const ExPolygons &outline, coord_t spacing)
{
    // The loops of opposite edges meet where the surface is an odd number of spacings across.
    const Point size  = get_extents(outline).size();
    ExPolygons  inner = outline;
    coord_t     inset = 0;
    for (coord_t step = std::min(size.x(), size.y()) / 4; step > scaled<coord_t>(0.002); step /= 2)
        if (ExPolygons next = offset_ex(inner, -float(step)); !next.empty()) {
            inner  = std::move(next);
            inset += step;
        }
    const double fitted = 2. * inset / (2 * (inset / spacing) + 1);
    return fitted > 0.8 * spacing && fitted < 1.2 * spacing ? coord_t(fitted) : spacing;
}

namespace {

// How far a polygon turns at a point, to the left.
double turn_at(const Points &pts, size_t i)
{
    const Vec2d in  = (pts[i] - pts[prev_idx_modulo(i, pts)]).cast<double>();
    const Vec2d out = (pts[next_idx_modulo(i, pts)] - pts[i]).cast<double>();
    return std::atan2(cross2(in, out), in.dot(out));
}

// A polygon's edge by the distance along it.
struct Edge
{
    explicit Edge(const Points &points) : points(points), lines(to_lines(Polygon(points))), at{0.}
    {
        for (const Line &line : lines.get_lines())
            at.push_back(at.back() + line.length());
    }
    double length() const { return at.back(); }
    double nearest(const Point &point) const
    {
        const auto [distance, idx, foot] = lines.distance_from_lines_extra<false>(point);
        return at[idx] + (foot - lines.get_line(idx).a.cast<double>()).norm();
    }
    Vec2d point(double along) const
    {
        along = std::fmod(along, length());
        const size_t idx  = std::min<size_t>(std::upper_bound(at.begin(), at.end(), along) - at.begin(), points.size()) - 1;
        const Line  &line = lines.get_line(idx);
        return line.a.cast<double>() + line.vector().cast<double>() * ((along - at[idx]) / std::max(line.length(), 1.));
    }

    Points                              points;
    AABBTreeLines::LinesDistancer<Line> lines;
    std::vector<double>                 at;
};

// Whether an outline has inner corners, where Arachne's lines turn round, and whether all of their sides are long enough to stay sharp.
struct InnerCorners { bool any{ false }, sharp{ true }; };

InnerCorners inner_corners(const ExPolygons &outline, double min_side)
{
    InnerCorners out;
    for (const Polygon &polygon : to_polygons(outline)) {
        const Points &pts = polygon.points;
        for (size_t i = 0; i < pts.size(); ++i)
            if (turn_at(pts, i) < -PI / 4.5) {
                out.any = true;
                if ((pts[i] - pts[prev_idx_modulo(i, pts)]).cast<double>().norm() < min_side ||
                    (pts[next_idx_modulo(i, pts)] - pts[i]).cast<double>().norm() < min_side)
                    out.sharp = false;
            }
    }
    return out;
}

Arachne::ExtrusionLine closed_wall(const Points &points, const std::vector<double> &widths, size_t inset)
{
    Arachne::ExtrusionLine wall(inset, false);
    wall.is_closed = true;
    for (size_t i = 0; i <= points.size(); ++i)
        wall.junctions.emplace_back(points[i % points.size()], coord_t(widths[i % points.size()]), coord_t(inset));
    return wall;
}

std::vector<Arachne::VariableWidthLines> arachne_walls(const Polygons &outline, coord_t spacing, double nozzle, double layer_height)
{
    const Point   size  = get_extents(outline).size();
    const coord_t count = std::max(size.x(), size.y()) / spacing + 1;

    Arachne::WallToolPathsParams input_params;
    input_params.min_bead_width                   = 0.85 * nozzle;
    input_params.min_feature_size                 = 0.25 * nozzle;
    input_params.wall_transition_length           = 1.0 * nozzle;
    input_params.wall_transition_angle            = 10;
    input_params.wall_transition_filter_deviation = 0.25 * nozzle;
    input_params.wall_distribution_count          = 1;

    Arachne::WallToolPaths wallToolPaths(outline, spacing, spacing, count, 0, layer_height, input_params);
    return wallToolPaths.getToolPaths();
}

// Lines across a ring in order round it, as pairs of a point of its contour and the way to one of its hole.
std::vector<std::pair<Vec2d, Vec2d>> ring_spokes(const ExPolygon &ring)
{
    Points hole_points = ring.holes.front().points;
    std::reverse(hole_points.begin(), hole_points.end());
    const Edge contour(ring.contour.points), hole(hole_points);

    // From each sharp corner to the nearest point of the other edge.
    std::vector<std::pair<double, double>> corners;
    for (size_t i = 0; i < contour.points.size(); ++i)
        if (std::abs(turn_at(contour.points, i)) > PI / 6.)
            corners.emplace_back(contour.at[i], hole.nearest(contour.points[i]));
    for (size_t i = 0; i < hole.points.size(); ++i)
        if (std::abs(turn_at(hole.points, i)) > PI / 6. &&
            std::none_of(corners.begin(), corners.end(), [&](const auto &corner) { return (hole.point(corner.second) - hole.points[i].cast<double>()).norm() < SCALED_EPSILON; }))
            corners.emplace_back(contour.nearest(hole.points[i]), hole.at[i]);
    if (corners.empty())
        corners.emplace_back(0., hole.nearest(contour.points.front()));
    std::sort(corners.begin(), corners.end());
    corners.emplace_back(corners.front().first + contour.length(), corners.front().second + hole.length());
    for (size_t k = 1; k + 1 < corners.size(); ++k)
        if (corners[k].second < corners[k - 1].second)
            corners[k].second += hole.length();
    if (!std::is_sorted(corners.begin(), corners.end(), [](const auto &a, const auto &b) { return a.second < b.second; }))
        return {};

    // Between two of them, from every other point of either edge, as far along the one edge as along the other.
    std::vector<std::pair<Vec2d, Vec2d>> spokes;
    for (size_t k = 0; k + 1 < corners.size(); ++k) {
        const auto [contour0, hole0] = corners[k];
        const auto [contour1, hole1] = corners[k + 1];
        std::vector<double> stops{0.};
        for (const auto &[edge, from, to] : {std::make_tuple(&contour, contour0, contour1), std::make_tuple(&hole, hole0, hole1)})
            for (double lap = 0.; lap <= edge->length(); lap += edge->length())
                for (const double at : edge->at)
                    if (at + lap > from + SCALED_EPSILON && at + lap < to - SCALED_EPSILON)
                        stops.push_back((at + lap - from) / (to - from));
        std::sort(stops.begin(), stops.end());
        for (const double stop : stops) {
            const Vec2d from = contour.point(contour0 + stop * (contour1 - contour0));
            spokes.emplace_back(from, hole.point(hole0 + stop * (hole1 - hole0)) - from);
        }
    }
    return spokes;
}

// Loops all the way round a surface with one hole, as wide as they are apart, or none.
std::vector<Arachne::VariableWidthLines> ring_walls(const ExPolygon &ring, coord_t spacing, double nozzle)
{
    const auto   spokes = ring_spokes(ring);
    if (spokes.empty())
        return {};
    const double across = 2. * ring.area() / (ring.contour.length() + ring.holes.front().length());
    // Arachne's limit on the width of a line, or that of lines set finer than it. Two lines go where one would be twice as wide.
    const double slimmest = 0.85 * std::min(double(spacing), scaled<double>(nozzle));
    // As many loops as keep all of them wide enough.
    for (int count = int(std::lround(across / spacing)); count > 0;) {
        std::vector<Arachne::VariableWidthLines> walls(count);
        double narrowest = std::numeric_limits<double>::max(), widest = 0.;
        for (int k = 0; k < count; ++k) {
            Points              points;
            std::vector<double> widths;
            double              last_width = 0.;
            for (size_t i = 0; i < spokes.size(); ++i) {
                const auto &[from0, across0] = spokes[i];
                const auto &[from1, across1] = spokes[(i + 1) % spokes.size()];
                const Vec2d p0 = from0 + across0 * (k + 0.5) / count, p1 = from1 + across1 * (k + 0.5) / count;
                if ((p1 - p0).norm() < SCALED_EPSILON)
                    continue;
                // A loop is as wide as the spokes step across it.
                const Vec2d  step = perp(Vec2d(p1 - p0)).normalized() / count;
                const double w0 = across0.dot(step), w1 = across1.dot(step);
                points.emplace_back(p0.cast<coord_t>());
                widths.push_back(0.5 * (last_width + w0));
                last_width = w1;
                narrowest  = std::min({narrowest, w0, w1});
                widest     = std::max({widest, w0, w1});
            }
            if (points.size() < 3)
                return {};
            widths.front() += 0.5 * last_width;
            walls[k].emplace_back(closed_wall(points, widths, k));
        }
        if (narrowest >= slimmest)
            return widest <= 2. * slimmest ? walls : std::vector<Arachne::VariableWidthLines>();
        count = std::min(count - 1, int(count * narrowest / slimmest));
    }
    return {};
}

std::vector<Arachne::VariableWidthLines> fit_walls(const ExPolygon &surface, const ExPolygons &outline, coord_t spacing, double nozzle, double layer_height)
{
    const InnerCorners corners = inner_corners(outline, 5. * spacing);

    std::vector<Arachne::VariableWidthLines> walls;
    ExPolygons                               gaps;
    coord_t                                  fitted = spacing;
    if (corners.any && corners.sharp) {
        fitted = concentric_spacing(outline, spacing);
        // Clipper's default limit would cut off the sharp tips of the loops.
        constexpr double miter = 4.;
        for (ExPolygons rest = offset_ex(outline, 0.5f * fitted); !rest.empty();) {
            const ExPolygons loops = intersection_ex(offset2_ex(rest, -0.95f * fitted, 0.45f * fitted, jtMiter, miter), offset_ex(rest, -0.45f * fitted));
            append(gaps, diff_ex(rest, offset_ex(loops, 0.5f * fitted, jtMiter, miter)));
            walls.emplace_back();
            for (const Polygon &loop : to_polygons(loops))
                walls.back().emplace_back(closed_wall(loop.points, std::vector<double>(loop.points.size(), double(fitted)), walls.size() - 1));
            rest = offset_ex(loops, -0.5f * fitted);
        }
        gaps = opening_ex(gaps, scaled<float>(0.125 * nozzle));
        if (gaps.empty())
            return walls;
    }
    if (corners.sharp && outline.size() == 1 && outline.front().holes.size() == 1)
        if (const ExPolygons ring = offset_ex(outline, 0.5f * spacing); ring.size() == 1 && ring.front().holes.size() == 1)
            if (auto loops = ring_walls(ring.front(), spacing, nozzle); !loops.empty())
                return loops;
    if (walls.empty())
        return arachne_walls(offset(surface, 0.5f * spacing), spacing, nozzle, layer_height);
    // Arachne fills what the loops leave.
    for (Arachne::VariableWidthLines &lines : arachne_walls(to_polygons(gaps), fitted, nozzle, layer_height)) {
        for (Arachne::ExtrusionLine &line : lines)
            line.inset_idx += walls.size();
        append(walls.back(), std::move(lines));
    }
    return walls;
}

} // namespace

std::vector<Arachne::VariableWidthLines> concentric_walls(const ExPolygon &surface, coord_t spacing, const PrintConfig &config, double layer_height, double density)
{
    const double nozzle = *std::min_element(config.nozzle_diameter.values.begin(), config.nozzle_diameter.values.end());
    // Fitted as if each line filled its share of the surface.
    std::vector<Arachne::VariableWidthLines> walls = fit_walls(surface, concentric_outline({surface}, spacing), coord_t(spacing / density), nozzle / density, layer_height);
    if (density != 1.)
        for (Arachne::VariableWidthLines &lines : walls)
            for (Arachne::ExtrusionLine &line : lines)
                for (Arachne::ExtrusionJunction &junction : line.junctions)
                    junction.w = coord_t(junction.w * density);
    return walls;
}

void FillConcentric::_fill_surface_single(
    const FillParams                &params, 
    unsigned int                     thickness_layers,
    const std::pair<float, Point>   &direction, 
    ExPolygon                        expolygon,
    Polylines                       &polylines_out)
{
    // no rotation is supported for this infill pattern
    BoundingBox bounding_box = expolygon.contour.bounding_box();
    
    coord_t min_spacing = scale_(this->spacing) * params.multiline;
    coord_t distance = coord_t(min_spacing / params.density);
    // A non-positive step never shrinks the region, so the inset loop below would not end.
    if (min_spacing <= 0 || distance <= 0)
        return;
    
    if (params.density > 0.9999f && !params.dont_adjust) {
        distance = this->_adjust_solid_spacing(bounding_box.size()(0), distance);
        this->spacing = unscale<double>(distance);
    }

    // Contract surface polygon by half line width to avoid excesive overlap with perimeter
    ExPolygons contracted = offset_ex(expolygon, -float(scale_(0.5 * (params.multiline - 1) * this->spacing )));

    // Orca: the loops of both edges of a sparse ring meet evenly, not two crowded together in the middle.
    if (params.density <= 0.9999f && contracted.size() == 1 && !contracted.front().holes.empty()) {
        contracted = concentric_outline(contracted, min_spacing);
        distance   = concentric_spacing(contracted, distance);
    }

    Polygons loops = to_polygons(contracted);

    ExPolygons last { contracted };
    while (! last.empty()) {
        last = offset2_ex(last, -(distance + min_spacing/2), +min_spacing/2);
        append(loops, to_polygons(last));
    }

    // Orca: round the corners of the loops. Unlike the other patterns these are never clipped to the
    // fill region - they are its offsets - so a corner may only be rounded where the curve replacing it
    // stays inside. Rounding cuts toward the inside of the turn, which around a hole, at a concave
    // feature or across a thin region is outside the fill and would put the extrusion over a wall.
    // The reach is capped at half the distance between two loops as well: a loop is as long as the
    // object, and a corner cut by half of its side would swallow the neighbouring loops.
    auto corner_stays_inside = [&contracted](const Vec2d &from, const Vec2d &to) {
        // The straight chord between the ends of the curve is the deepest the curve can cut.
        for (const double t : { 0.25, 0.5, 0.75 }) {
            const Vec2d  sample = from + t * (to - from);
            const Point  point(coord_t(sample.x()), coord_t(sample.y()));
            if (std::none_of(contracted.begin(), contracted.end(),
                             [&point](const ExPolygon &region) { return region.contains(point); }))
                return false;
        }
        return true;
    };
    smooth_polygons_corners(loops, params.corner_smoothing(), 0.5 * distance, corner_stays_inside);

    // generate paths from the outermost to the innermost, to avoid
    // adhesion problems of the first central tiny loops
    loops = union_pt_chained_outside_in(loops);

    // Orca: an outward fill order prints the innermost loops first instead.
    if (params.fill_order == SurfaceFillOrder::Outward)
        std::reverse(loops.begin(), loops.end());
    
    // split paths using a nearest neighbor search
    size_t iPathFirst = polylines_out.size();
    Point last_pos(0, 0);
    for (const Polygon &loop : loops) {
        polylines_out.emplace_back(loop.split_at_index(last_pos.nearest_point_index(loop.points)));
        last_pos = polylines_out.back().last_point();
    }

    // Apply multiline offset if needed
    multiline_fill(polylines_out, params, spacing);

    // clip the paths to prevent the extruder from getting exactly on the first point of the loop
    // Keep valid paths only.
    size_t j = iPathFirst;
    for (size_t i = iPathFirst; i < polylines_out.size(); ++ i) {
        polylines_out[i].clip_end(this->loop_clipping);
        if (polylines_out[i].is_valid()) {
            if (j < i)
                polylines_out[j] = std::move(polylines_out[i]);
            ++ j;
        }
    }
    if (j < polylines_out.size())
        polylines_out.erase(polylines_out.begin() + j, polylines_out.end());
    //TODO: return ExtrusionLoop objects to get better chained paths,
    // otherwise the outermost loop starts at the closest point to (0, 0).
    // We want the loops to be split inside the G-code generator to get optimum path planning.
}

BridgeLoopStart::BridgeLoopStart(const ExPolygon &surface, const FillParams &params, coord_t spacing) : m_tolerance(0.5 * spacing)
{
    if (params.extrusion_role == erBridgeInfill && params.lower_slices != nullptr)
        m_support = AABBTreeLines::LinesDistancer<Line>(to_lines(
            ClipperUtils::clip_clipper_polygons_with_subject_bbox(*params.lower_slices, get_extents(surface).inflated(scaled<double>(5.)))));
}

int BridgeLoopStart::operator()(const Points &loop, const Point &nearest_to) const
{
    if (m_support.get_lines().empty())
        return nearest_to.nearest_point_index(loop);
    std::vector<double> distances;
    distances.reserve(loop.size());
    for (const Point &point : loop)
        distances.emplace_back(std::max(0., double(m_support.distance_from_lines<true>(point))));
    const double limit = *std::min_element(distances.begin(), distances.end()) + m_tolerance;
    int          start = 0;
    double       best  = std::numeric_limits<double>::max();
    for (size_t i = 0; i < loop.size(); ++ i)
        if (const double d = (loop[i] - nearest_to).cast<double>().squaredNorm(); distances[i] <= limit && d < best) {
            best  = d;
            start = int(i);
        }
    return start;
}

void FillConcentric::_fill_surface_single(const FillParams& params,
    unsigned int                   thickness_layers,
    const std::pair<float, Point>& direction,
    ExPolygon                      expolygon,
    ThickPolylines& thick_polylines_out)
{
    assert(params.use_arachne);
    assert(this->print_config != nullptr && this->print_object_config != nullptr);

    // no rotation is supported for this infill pattern
    coord_t min_spacing = scaled<coord_t>(this->spacing);
    if (min_spacing <= 0)
        return;

    // Orca: the loops of a bridge are fitted at any density, as gaps between them would be holes in it.
    const bool bridge = is_bridge(params.extrusion_role);
    if (bridge || (params.density > 0.9999f && !params.dont_adjust)) {
        std::vector<Arachne::VariableWidthLines>   loops = concentric_walls(expolygon, min_spacing, *this->print_config, params.layer_height, bridge ? params.density : 1.);
        std::vector<const Arachne::ExtrusionLine*> all_extrusions;
        for (Arachne::VariableWidthLines& loop : loops) {
            if (loop.empty())
                continue;
            for (const Arachne::ExtrusionLine& wall : loop)
                all_extrusions.emplace_back(&wall);
        }

        // Orca: a forced fill order prints the loops in strictly monotonic depth order so
        // that surfaces broken up by holes or slots cannot hop outward and back inward.
        const bool forced_fill_order = params.fill_order != SurfaceFillOrder::Default;
        if (forced_fill_order) {
            const bool outward = params.fill_order == SurfaceFillOrder::Outward;
            std::stable_sort(all_extrusions.begin(), all_extrusions.end(),
                             [outward](const Arachne::ExtrusionLine *a, const Arachne::ExtrusionLine *b) {
                                 return outward ? a->inset_idx > b->inset_idx : a->inset_idx < b->inset_idx;
                             });
        }

        // Split paths using a nearest neighbor search.
        const BridgeLoopStart start_index(expolygon, params, min_spacing);
        size_t firts_poly_idx = thick_polylines_out.size();
        Point  last_pos(0, 0);
        for (const Arachne::ExtrusionLine* extrusion : all_extrusions) {
            if (extrusion->empty())
                continue;

            ThickPolyline thick_polyline = Arachne::to_thick_polyline(*extrusion);
            if (extrusion->is_closed)
                thick_polyline.start_at_index(start_index(thick_polyline.points, last_pos));
            thick_polylines_out.emplace_back(std::move(thick_polyline));
            last_pos = thick_polylines_out.back().last_point();
        }

        // clip the paths to prevent the extruder from getting exactly on the first point of the loop
        // Keep valid paths only.
        size_t j = firts_poly_idx;
        for (size_t i = firts_poly_idx; i < thick_polylines_out.size(); ++i) {
            thick_polylines_out[i].clip_end(this->loop_clipping);
            if (thick_polylines_out[i].is_valid()) {
                if (j < i)
                    thick_polylines_out[j] = std::move(thick_polylines_out[i]);
                ++j;
            }
        }
        if (j < thick_polylines_out.size())
            thick_polylines_out.erase(thick_polylines_out.begin() + int(j), thick_polylines_out.end());

        if (!forced_fill_order)
            reorder_by_shortest_traverse(thick_polylines_out);
    }
    else {
        Polylines polylines;
        this->_fill_surface_single(params, thickness_layers, direction, expolygon, polylines);
        append(thick_polylines_out, to_thick_polylines(std::move(polylines), min_spacing));
    }
}

// The pieces of the loop outside of the holes, lengthened where it was cut. With ends at most max_gap apart it is closed.
static ThickPolylines cut_loop(const ThickPolyline &loop, const ExPolygons &holes, double lengthen, double max_gap)
{
    const Algorithm::SplittedLine split = Algorithm::split_line(loop.points, holes, false);
    if (split.empty())
        return { loop };

    auto width_at = [&loop](const Point &point, size_t segment) {
        const Point &a      = loop.points[segment];
        const double length = (loop.points[segment + 1] - a).cast<double>().norm();
        const double t      = std::min(1., (point - a).cast<double>().norm() / std::max(1., length));
        return loop.width[2 * segment] + t * (loop.width[2 * segment + 1] - loop.width[2 * segment]);
    };
    ThickPolylines pieces;
    bool           in_hole = true;
    for (size_t i = 0; i + 1 < split.size(); ++ i) {
        const Point &from = split[i].p;
        const Point &to   = split[i + 1].p;
        if (split[i].clipped)
            in_hole = true;
        else if (from != to) {
            if (in_hole) {
                pieces.emplace_back();
                pieces.back().points.emplace_back(from);
                in_hole = false;
            }
            const size_t segment = std::min(split[i].get_src_index(), loop.points.size() - 2);
            pieces.back().points.emplace_back(to);
            pieces.back().width.emplace_back(width_at(from, segment));
            pieces.back().width.emplace_back(width_at(to, segment));
        }
    }

    const Point &start = loop.first_point();
    const Point &end   = loop.last_point();
    // The start of a closed loop is no reason to cut it there too.
    if (pieces.size() > 1 && pieces.front().first_point() == start && pieces.back().last_point() == end &&
        (end - start).cast<double>().norm() <= max_gap) {
        ThickPolyline &last  = pieces.back();
        ThickPolyline &first = pieces.front();
        if (start == end)
            last.points.pop_back();
        else {
            last.width.emplace_back(last.width.back());
            last.width.emplace_back(first.width.front());
        }
        append(last.points, first.points);
        append(last.width, first.width);
        pieces.erase(pieces.begin());
    }

    for (ThickPolyline &piece : pieces) {
        if (piece.first_point() != start) {
            piece.extend_start(lengthen);
            piece.width.insert(piece.width.begin(), 2, piece.width.front());
        }
        if (piece.last_point() != end) {
            piece.extend_end(lengthen);
            piece.width.insert(piece.width.end(), 2, piece.width.back());
        }
    }
    return pieces;
}

// Orders the pieces of a loop along it, starting from the end of a piece nearest to the point.
static void start_nearest_to(ThickPolylines &pieces, const Point &point)
{
    size_t nearest  = 0;
    bool   from_end = false;
    double best     = std::numeric_limits<double>::max();
    for (size_t i = 0; i < pieces.size(); ++ i)
        for (const bool end : { false, true })
            if (const double d = ((end ? pieces[i].last_point() : pieces[i].first_point()) - point).cast<double>().squaredNorm(); d < best) {
                best     = d;
                nearest  = i;
                from_end = end;
            }
    if (from_end) {
        std::reverse(pieces.begin(), pieces.end());
        for (ThickPolyline &piece : pieces)
            piece.reverse();
        nearest = pieces.size() - 1 - nearest;
    }
    std::rotate(pieces.begin(), pieces.begin() + nearest, pieces.end());
}

// Orders the lines by the shortest path.
static ThickPolylines chain_lines(ThickPolylines &&lines)
{
    ExtrusionPaths paths;
    paths.reserve(lines.size());
    for (const ThickPolyline &line : lines) {
        paths.emplace_back(erNone);
        paths.back().polyline.append(Point3(line.first_point()));
        paths.back().polyline.append(Point3(line.last_point()));
    }
    ThickPolylines out;
    out.reserve(lines.size());
    for (const auto &[idx, reversed] : chain_extrusion_paths(paths)) {
        out.emplace_back(std::move(lines[idx]));
        if (reversed)
            out.back().reverse();
    }
    return out;
}

ThickPolylines FillContourConcentric::cut_at_holes(ThickPolylines &&loops, const ExPolygon &region, SurfaceFillOrder fill_order) const
{
    Polygons holes = region.holes;
    polygons_reverse(holes);
    const ExPolygons grown = offset_ex(holes, float(scale_(0.5 * this->spacing - this->overlap)));
    if (grown.empty())
        return std::move(loops);

    ThickPolylines out;
    for (const ThickPolyline &loop : loops) {
        // The pieces end as close to the hole as rectilinear lines do.
        ThickPolylines pieces = cut_loop(loop, grown, scale_(0.45 * this->spacing), this->loop_clipping + SCALED_EPSILON);
        const bool     whole  = pieces.size() == 1 && pieces.front().points == loop.points;
        if (fill_order != SurfaceFillOrder::Default && ! whole && ! out.empty())
            start_nearest_to(pieces, out.back().last_point());
        append(out, std::move(pieces));
    }
    return fill_order == SurfaceFillOrder::Default ? chain_lines(std::move(out)) : out;
}

Polylines FillContourConcentric::fill_surface(const Surface *surface, const FillParams &params)
{
    const Surface        contour(*surface, ExPolygon(surface->expolygon.contour));
    Polylines            loops = FillConcentric::fill_surface(&contour, params);
    const ThickPolylines cut   = this->cut_at_holes(to_thick_polylines(std::move(loops), scale_(this->spacing)), surface->expolygon, params.fill_order);
    return Polylines(cut.begin(), cut.end());
}

ThickPolylines FillContourConcentric::fill_surface_arachne(const Surface *surface, const FillParams &params)
{
    const Surface contour(*surface, ExPolygon(surface->expolygon.contour));
    return this->cut_at_holes(FillConcentric::fill_surface_arachne(&contour, params), surface->expolygon, params.fill_order);
}

} // namespace Slic3r
