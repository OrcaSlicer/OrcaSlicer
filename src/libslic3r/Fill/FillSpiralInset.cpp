#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Fill/FillBase.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/PrintConfig.hpp"

#include "FillConcentric.hpp"
#include "FillSpiralInset.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <math.h>
#include <utility>
#include <vector>
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/Line.hpp"

namespace Slic3r {

// Index of the corner the spiral should start at. Every following loop is split at the point nearest
// the end of the one before it, so this choice propagates inwards and decides where the whole spiral
// hands over from ring to ring. A tight corner is the worst place for it: there the next ring
// retreats along the bisector by spacing/sin(angle), so the spiral has to strike out several spacings
// to reach it instead of stepping across to a ring running parallel one spacing away.
//
// A right angle is taken first when the loop has one. It clips cleanly, since the trimming below
// scales with 1/sin(angle) and so is at its shortest and least sensitive there, and it holds its
// shape as the loop is offset inwards, which keeps the handover in the same place ring after ring.
// Failing that the widest corner is the flattest stretch on offer, which is the next best handover.
// A straight point is no corner at all and only turns up as an artefact of the offsetting, so it is
// skipped.
static int find_spiral_start_corner(const Polygon& loop)
{
    const size_t n = loop.points.size();
    if (n < 3)
        return 0;

    // cos(85 deg): a corner within five degrees of square counts as a right angle.
    static const double right_angle_cos = 0.08716;
    // cos(179 deg): anything flatter than this counts as a straight point rather than a corner.
    static const double straight_cos = -0.99985;

    // Only convex corners qualify. A reflex corner spans the same angle between its two edges but
    // bulges the other way, so the next ring in steps away from it along the bisector instead of
    // hugging it, and starting there hands over across a long diagonal on every single ring. Loops
    // arrive counter-clockwise, in which case a convex corner turns left, but check the winding
    // rather than trust it. A closed loop always has at least one convex corner.
    const double convex_turn = loop.is_counter_clockwise() ? 1.0 : -1.0;

    double best_right_cos = right_angle_cos;
    int    best_right     = -1;
    double best_wide_cos  = 1.0;
    int    best_wide      = -1;
    for (size_t i = 0; i < n; ++i) {
        const Point& p_prev = loop.points[(i - 1 + n) % n];
        const Point& p      = loop.points[i];
        const Point& p_next = loop.points[(i + 1) % n];

        Vec2d  e_in  = (p - p_prev).cast<double>();
        Vec2d  e_out = (p_next - p).cast<double>();
        double len1  = e_in.norm();
        double len2  = e_out.norm();
        if (len1 < 1e-6 || len2 < 1e-6)
            continue;
        if (convex_turn * (e_in.x() * e_out.y() - e_in.y() * e_out.x()) <= 0.0)
            continue;

        // Cosine of the angle the two edges span at the corner: 1 at a spike, 0 square, -1 straight.
        double cos_val = -e_in.dot(e_out) / (len1 * len2);
        if (std::abs(cos_val) < best_right_cos) {
            best_right_cos = std::abs(cos_val);
            best_right     = int(i);
        }
        if (cos_val > straight_cos && cos_val < best_wide_cos) {
            best_wide_cos = cos_val;
            best_wide     = int(i);
        }
    }
    if (best_right >= 0)
        return best_right;
    // A loop smooth enough to have no corner at all, a circle say, hands over equally well anywhere.
    return best_wide < 0 ? 0 : best_wide;
}

// Length to trim off the end of a loop so that it does not overlap the start of the next one.
// The theoretical gap is distance/sin(alpha), alpha being the angle between the last segment of the
// loop and the first segment of the next one.
static double loop_clip_length(const Polyline& loop_path, const double gap)
{
    const Point& p_prev = loop_path.points[loop_path.points.size() - 2];
    const Point& p_last = loop_path.points.back();
    const Point& p_next = loop_path.points[1];
    Vec2d        v1     = (p_last - p_prev).cast<double>();
    Vec2d        v2     = (p_next - p_last).cast<double>();
    if (v1.norm() < 1e-6 || v2.norm() < 1e-6)
        return gap;

    double alpha = std::atan2(std::abs(v1.x() * v2.y() - v1.y() * v2.x()), v1.dot(v2));
    // Outside 45deg < alpha < 120deg the 1/sin(alpha) term would clip far too much, so fall back to the plain gap.
    return (alpha > M_PI / 4 && alpha < 2 * M_PI / 3) ? gap / std::sin(alpha) : gap;
}

// Chain the loops of one surface into as few continuous spirals as its shape allows. The loops arrive
// ordered outside in, depth first.
static Polylines generate_spiral_insets(const FillParams& params, const Polygons& loops, const coord_t distance, const ExPolygon& original_expoly)
{
    Polylines output;
    Polyline  spiral;
    Point     current_pos(0, 0);
    // Index into loops of the innermost loop appended to the spiral currently being built.
    int innermost_loop = -1;

    // Whether the spiral can run straight from one point to the other. The run across is extruded,
    // not travelled, so it has to be a genuine step over to the ring alongside:
    //  - up to a ring spacing and a half it cannot leave the material, and needs no check at all,
    //    which covers all but a few of the loops;
    //  - beyond that it is tested against the surface, which catches the points that are close in a
    //    straight line but separated by a hole or a notch;
    //  - past four spacings it is refused outright. A handover does stretch at a corner, where the
    //    next ring retreats along the bisector by spacing/sin(angle), but four spacings is already a
    //    fifteen degree wedge, and down a wedge that tight the run across would trace the bisector,
    //    which is where the tail is filled from anyway. Anything longer is a traverse across the
    //    surface that prints over what it crosses. Breaking the spiral leaves the G-code to travel it.
    const double free_hop = 1.5 * double(distance);
    const double max_hop  = 4.0 * double(distance);
    auto reachable = [&](const Point& from, const Point& to) {
        const double hop = from.distance_to(to);
        if (hop > max_hop)
            return false;
        return hop <= free_hop || original_expoly.contains(Line(from, to));
    };

    // The centre point plugs the pin hole left in the middle of an island, it is not meant to
    // traverse it, so it is only worth adding when the innermost loop has shrunk to about a ring.
    const double max_center_stub = 2.0 * double(distance);

    // Emit the spiral built so far as one path and start over on a fresh island.
    auto flush_spiral = [&]() {
        if (spiral.empty())
            return;
        // Run into the middle of the innermost loop so the island's centre is filled instead of being
        // left as a pin hole. Only where there is a hole to fill: the loop has to still enclose open
        // space once its own bead is accounted for, or the stub just runs back over that bead. And
        // the point has to sit inside the loop and be reachable, or it runs off across the surface.
        if (innermost_loop >= 0) {
            const Polygon& innermost = loops[innermost_loop];
            const Point    centroid  = innermost.centroid();
            if (!offset(innermost, -float(0.5 * double(distance))).empty() && centroid != spiral.last_point() &&
                spiral.last_point().distance_to(centroid) <= max_center_stub && innermost.contains(centroid) &&
                reachable(spiral.last_point(), centroid))
                spiral.points.emplace_back(centroid);
        }
        output.emplace_back(std::move(spiral));
        spiral.clear();
        innermost_loop = -1;
        current_pos    = Point(0, 0);
    };

    for (size_t i = 0; i < loops.size(); ++i) {
        const Polygon& loop = loops[i];
        if (loop.points.empty())
            continue;

        // The loop is opened into a path with the split point repeated at both ends, so a usable one
        // has at least 3 points.
        Polyline loop_path = loop.split_at_index(spiral.empty() ? find_spiral_start_corner(loop) : current_pos.nearest_point_index(loop.points));
        if (loop_path.size() < 3)
            continue;

        // Island jumping: the loops are ordered by their nesting, depth first, so the next one
        // continues the current spiral exactly when it lies inside the one just laid down. Distance
        // cannot stand in for that test: at a sharp corner the next ring retreats along the bisector
        // by spacing/sin(angle), which leaves it several spacings away while still being the very
        // next ring in, and the spiral would break off at every spike.
        const bool same_island = innermost_loop >= 0 && loops[innermost_loop].contains(loop_path.points.front());
        if (!spiral.empty() && (!same_island || !reachable(spiral.last_point(), loop_path.points.front()))) {
            flush_spiral();
            loop_path = loop.split_at_index(find_spiral_start_corner(loop));
            if (loop_path.size() < 3)
                continue;
        }

        // Clip the end of the loop to leave room for the run into the next one. The last loop of the
        // surface has no successor, so it only gives up half of the gap.
        loop_path.clip_end(loop_clip_length(loop_path, (i + 1 == loops.size() ? 0.5 : 1.0) * double(distance)));
        // Clipping empties the path when the loop is shorter than the clipping length, which happens
        // on the degenerate slivers that offsetting leaves behind. Such a loop carries no extrusion.
        if (loop_path.size() < 2)
            continue;

        spiral.append(std::move(loop_path));
        innermost_loop = int(i);
        current_pos    = spiral.last_point();
    }

    flush_spiral();

    // An outward fill order runs every spiral from its centre to its outer edge, innermost island first.
    if (params.fill_order != SurfaceFillOrder::Inward) {
        for (Polyline& path : output)
            path.reverse();
        std::reverse(output.begin(), output.end());
    }

    return output;
}

void FillSpiralInset::_fill_surface_single(const FillParams& params,
                                                unsigned int thickness_layers,
                                                const std::pair<float, Point>& direction,
                                                ExPolygon expolygon,
                                                Polylines& polylines_out)
{
    BoundingBox bounding_box = expolygon.contour.bounding_box();

    coord_t min_spacing = scale_(this->spacing);
    coord_t distance    = coord_t(min_spacing / params.density);

    if (params.density > 0.9999f && !params.dont_adjust) {
        distance      = this->_adjust_solid_spacing(bounding_box.size()(0), distance);
        this->spacing = unscale<double>(distance);
    }

    // Orca: a copy, as the chaining below still tests its runs across against the surface.
    ExPolygons last{expolygon};
    // Orca: the loops of both edges of a sparse ring meet evenly, not two crowded together in the middle.
    if (params.density <= 0.9999f && !expolygon.holes.empty())
        last = concentric_outline(last, min_spacing, distance);

    Polygons loops = to_polygons(last);
    while (!last.empty()) {
        last = offset2_ex(last, -(distance + min_spacing / 2), +min_spacing / 2);
        append(loops, to_polygons(last));
    }

    // Orders the loops outside in, depth first, which is the order the chaining below expects.
    loops = union_pt_chained_outside_in(loops);

    append(polylines_out, generate_spiral_insets(params, loops, distance, expolygon));
}

void FillSpiralInset::_fill_surface_single(const FillParams& params,
                                                unsigned int thickness_layers,
                                                const std::pair<float, Point>& direction,
                                                ExPolygon expolygon,
                                                ThickPolylines& thick_polylines_out)
{
    // Only a solid surface is worth fitting the loops to; a sparse one falls back to plain loops.
    if (params.density <= 0.9999f || params.dont_adjust) {
        Polylines polylines;
        this->_fill_surface_single(params, thickness_layers, direction, expolygon, polylines);
        append(thick_polylines_out, to_thick_polylines(std::move(polylines), scaled<coord_t>(this->spacing)));
        return;
    }

    coord_t min_spacing = scaled<coord_t>(this->spacing);
    if (min_spacing <= 0)
        return;
    const coord_t nozzle = scaled<coord_t>(params.flow.nozzle_diameter());
    if (ThickPolylines loops = ring_loops(expolygon, min_spacing, nozzle); !loops.empty()) {
        ThickPolyline spiral;
        for (ThickPolyline& loop : loops) {
            // The end of each loop makes room for the run across to the next.
            loop.clip_end(loop_clip_length(loop, loop.width.front()));
            if (!loop.is_valid())
                continue;
            loop.width.resize(2 * loop.points.size() - 2);
            if (!spiral.empty())
                append(spiral.width, {spiral.width.back(), loop.width.front()});
            append(spiral.points, std::move(loop.points));
            append(spiral.width, std::move(loop.width));
        }
        if (params.fill_order != SurfaceFillOrder::Inward)
            spiral.reverse();
        thick_polylines_out.emplace_back(std::move(spiral));
        return;
    }
    // The open lines fill what the loops leave. They cannot join a spiral, so they go out as they are.
    auto [loops, open_lines] = concentric_loops(expolygon, min_spacing, nozzle);
    ThickPolylines spirals   = to_thick_polylines(generate_spiral_insets(params, union_pt_chained_outside_in(loops), min_spacing, expolygon), min_spacing);
    if (spirals.empty()) {
        append(thick_polylines_out, std::move(open_lines));
        return;
    }

    // The open lines lie mostly down the middle of an island, so each one prints at the centre end
    // of the nearest spiral, before an outward spiral and after an inward one, rather than after
    // every spiral, which brought the nozzle back across the surface for them.
    const bool outward = params.fill_order != SurfaceFillOrder::Inward;
    auto centre = [outward](const ThickPolyline& spiral) { return outward ? spiral.first_point() : spiral.last_point(); };
    auto dist2  = [](const Point& a, const Point& b) { return (a - b).cast<double>().squaredNorm(); };
    std::vector<ThickPolylines> beside(spirals.size());
    for (ThickPolyline& wall : open_lines) {
        size_t nearest = 0;
        double best    = std::numeric_limits<double>::max();
        for (size_t k = 0; k < spirals.size(); ++k) {
            const Point c = centre(spirals[k]);
            if (const double d = std::min(dist2(wall.first_point(), c), dist2(wall.last_point(), c)); d < best) {
                best    = d;
                nearest = k;
            }
        }
        beside[nearest].emplace_back(std::move(wall));
    }

    for (size_t k = 0; k < spirals.size(); ++k) {
        // Chain the walls away from the centre end, nearest end first.
        ThickPolylines& walls = beside[k];
        Point           pos   = centre(spirals[k]);
        for (size_t i = 0; i < walls.size(); ++i) {
            size_t next = i;
            bool   flip = false;
            double best = std::numeric_limits<double>::max();
            for (size_t j = i; j < walls.size(); ++j)
                for (const bool f : {false, true})
                    if (const double d = dist2(f ? walls[j].last_point() : walls[j].first_point(), pos); d < best) {
                        best = d;
                        next = j;
                        flip = f;
                    }
            std::swap(walls[i], walls[next]);
            if (flip)
                walls[i].reverse();
            pos = walls[i].last_point();
        }
        if (outward) {
            // Printed backwards, the chain ends at the centre, where the spiral starts.
            std::reverse(walls.begin(), walls.end());
            for (ThickPolyline& wall : walls)
                wall.reverse();
            append(thick_polylines_out, std::move(walls));
            thick_polylines_out.emplace_back(std::move(spirals[k]));
        } else {
            thick_polylines_out.emplace_back(std::move(spirals[k]));
            append(thick_polylines_out, std::move(walls));
        }
    }
}

} // namespace Slic3r
