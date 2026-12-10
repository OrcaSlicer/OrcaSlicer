#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../Surface.hpp"
#include "Algorithm/LineSplit.hpp"

#include "FillConcentric.hpp"
#include "libslic3r/Fill/FillBase.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "FillCornerSmoothing.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Polygon.hpp"
#include <algorithm>
#include "libslic3r/PrintConfig.hpp"
#include <cstddef>
#include <limits>
#include <libslic3r/ShortestPath.hpp>
#include <cmath>
#include <limits>
#include <tuple>
#include <utility>
#include <vector>
#include "libslic3r/ExtrusionEntity.hpp"

namespace Slic3r {

ExPolygons concentric_outline(const ExPolygons &surface, coord_t width, coord_t &spacing)
{
    // Walls round the corners of a hole by about their own width, and shrinking the surface back squares them.
    const float      reach   = 3.f * width;
    const ExPolygons squared = intersection_ex(surface, offset2_ex(surface, reach, -reach));
    // Every loop would repeat a notch in the edge, so fill those less than half a line deep.
    const ExPolygons core    = opening_ex(squared, 0.45f * width);
    const ExPolygons closed  = offset_ex(offset_ex(core, reach, jtRound, 0.1 * width), -reach);
    ExPolygons       outline = union_ex(squared, intersection_ex(closed, offset_ex(core, 0.5f * width)));

    // The loops of opposite edges meet where the surface is an odd number of spacings across.
    const Point size  = get_extents(outline).size();
    coord_t     inset = 0;
    for (coord_t step = std::min(size.x(), size.y()) / 4; step > SCALED_EPSILON; step /= 2)
        if (!offset_ex(outline, -float(inset + step)).empty())
            inset += step;
    const double fitted = 2. * inset / (2 * (inset / spacing) + 1);
    if (fitted > 0.8 * spacing && fitted < 1.2 * spacing)
        spacing = coord_t(fitted);
    return outline;
}

// Arachne's limit on the width of a line, or that of lines set finer than it. Two lines go where one would be twice as wide.
static double slimmest_line(coord_t spacing, coord_t nozzle) { return 0.85 * std::min(spacing, nozzle); }

// Lines across a ring, from a corner of its contour to one of its hole, in order round it: the shorter of the next two each time.
static std::vector<std::pair<Vec2d, Vec2d>> ring_spokes(const ExPolygon &ring)
{
    Points contour = ring.contour.points;
    Points hole    = ring.holes.front().points;
    std::reverse(hole.begin(), hole.end());
    std::rotate(contour.begin(), std::min_element(contour.begin(), contour.end()), contour.end());
    std::rotate(hole.begin(), hole.begin() + contour.front().nearest_point_index(hole), hole.end());
    contour.push_back(contour.front());
    hole.push_back(hole.front());

    std::vector<std::pair<Vec2d, Vec2d>> spokes;
    for (size_t i = 0, j = 0; i + 1 < contour.size() || j + 1 < hole.size();) {
        spokes.emplace_back(contour[i].cast<double>(), (hole[j] - contour[i]).cast<double>());
        if (j + 1 == hole.size() ||
            (i + 1 < contour.size() && (contour[i + 1] - hole[j]).squaredNorm() < (contour[i] - hole[j + 1]).squaredNorm()))
            ++i;
        else
            ++j;
    }
    return spokes;
}

ThickPolylines ring_loops(const ExPolygon &surface, coord_t spacing, coord_t nozzle)
{
    coord_t          unused = spacing;
    const ExPolygons rings  = offset_ex(concentric_outline({surface}, spacing, unused), 0.5f * spacing);
    if (rings.size() != 1 || rings.front().holes.size() != 1)
        return {};
    const ExPolygon &ring   = rings.front();
    const auto       spokes = ring_spokes(ring);
    const double     across = 2. * ring.area() / (ring.contour.length() + ring.holes.front().length());
    // As many loops as keep all of them wide enough.
    for (int count = int(std::lround(across / spacing)); count > 0; --count) {
        ThickPolylines loops(count);
        double         narrowest = std::numeric_limits<double>::max(), widest = 0.;
        for (int k = 0; k < count; ++k)
            for (size_t i = 0; i < spokes.size(); ++i) {
                const auto &[from0, across0] = spokes[i];
                const auto &[from1, across1] = spokes[(i + 1) % spokes.size()];
                const Vec2d p0 = from0 + across0 * (k + 0.5) / count, p1 = from1 + across1 * (k + 0.5) / count;
                if ((p1 - p0).norm() < SCALED_EPSILON)
                    continue;
                // A loop is as wide as the spokes step across it.
                const Vec2d  step = perp(Vec2d(p1 - p0)).normalized() / count;
                const double w0 = across0.dot(step), w1 = across1.dot(step);
                if (loops[k].empty())
                    loops[k].points.emplace_back(p0.cast<coord_t>());
                loops[k].points.emplace_back(i + 1 == spokes.size() ? loops[k].points.front() : Point(p1.cast<coord_t>()));
                append(loops[k].width, {w0, w1});
                narrowest = std::min({narrowest, w0, w1});
                widest    = std::max({widest, w0, w1});
            }
        if (const double slimmest = slimmest_line(spacing, nozzle); narrowest >= slimmest)
            return widest <= 2. * slimmest ? loops : ThickPolylines();
    }
    return {};
}

std::pair<Polygons, ThickPolylines> concentric_loops(const ExPolygon &surface, coord_t &spacing, coord_t nozzle)
{
    const ExPolygons outline = concentric_outline({surface}, spacing, spacing);

    Polygons   loops;
    ExPolygons gaps;
    for (ExPolygons rest = offset_ex(outline, 0.5f * spacing); !rest.empty();) {
        // Where both sides of a loop would not fit, a line fills the gap.
        const ExPolygons loop = offset2_ex(rest, -0.95f * spacing, 0.45f * spacing);
        append(gaps, diff_ex(rest, offset_ex(loop, 0.5f * spacing)));
        append(loops, to_polygons(loop));
        rest = offset_ex(loop, -0.5f * spacing);
    }
    ThickPolylines lines;
    for (const ExPolygon &gap : opening_ex(gaps, 0.125f * nozzle))
        gap.medial_axis(0.25 * nozzle, 3. * spacing, &lines);
    const double slimmest = slimmest_line(spacing, nozzle);
    for (ThickPolyline &line : lines)
        for (coordf_t &width : line.width)
            width = std::clamp(width, slimmest, 2. * slimmest);
    // The gap fill setting decides about the short ones.
    lines.erase(std::remove_if(lines.begin(), lines.end(), [spacing](const ThickPolyline &line) { return line.length() < 4. * spacing; }), lines.end());
    return {std::move(loops), std::move(lines)};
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
    if (params.density <= 0.9999f && contracted.size() == 1 && !contracted.front().holes.empty())
        contracted = concentric_outline(contracted, min_spacing, distance);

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

void FillConcentric::_fill_surface_single(const FillParams& params,
    unsigned int                   thickness_layers,
    const std::pair<float, Point>& direction,
    ExPolygon                      expolygon,
    ThickPolylines& thick_polylines_out)
{
    coord_t min_spacing = scaled<coord_t>(this->spacing);
    if (min_spacing <= 0)
        return;

    if (params.density > 0.9999f && !params.dont_adjust) {
        const coord_t  nozzle = scaled<coord_t>(params.flow.nozzle_diameter());
        ThickPolylines paths  = ring_loops(expolygon, min_spacing, nozzle), gaps;
        if (paths.empty()) {
            Polygons loops;
            std::tie(loops, gaps) = concentric_loops(expolygon, min_spacing, nozzle);
            // Split paths using a nearest neighbor search.
            Polylines polylines;
            Point     last_pos(0, 0);
            for (const Polygon &loop : loops) {
                polylines.emplace_back(loop.split_at_index(last_pos.nearest_point_index(loop.points)));
                last_pos = polylines.back().last_point();
            }
            paths = to_thick_polylines(std::move(polylines), min_spacing);
        }
        // Clip the paths to prevent the extruder from getting exactly on the first point of the loop.
        for (ThickPolyline &path : paths) {
            path.clip_end(this->loop_clipping);
            path.width.resize(path.is_valid() ? 2 * path.points.size() - 2 : 0);
        }
        paths.erase(std::remove_if(paths.begin(), paths.end(), [](const ThickPolyline &path) { return path.width.empty(); }), paths.end());

        // Orca: a forced fill order prints the loops in strictly monotonic depth order so
        // that surfaces broken up by holes or slots cannot hop outward and back inward.
        if (params.fill_order == SurfaceFillOrder::Outward)
            std::reverse(paths.begin(), paths.end());
        else if (params.fill_order == SurfaceFillOrder::Default)
            reorder_by_shortest_traverse(paths);
        append(thick_polylines_out, std::move(paths));

        reorder_by_shortest_traverse(gaps);
        append(thick_polylines_out, std::move(gaps));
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
