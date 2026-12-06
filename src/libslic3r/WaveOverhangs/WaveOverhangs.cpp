///|/ Wave overhang generation.
///|/
///|/ Wave overhangs algorithm: Janis A. Andersons (andersonsjanis).
///|/ Builds on arc-overhang algorithm by Steven McCulloch (stmcculloch).
///|/ PrusaSlicer integration: Steven McCulloch.
///|/ Port to OrcaSlicer: Dennis Klappe (dennisklappe).
///|/
///|/ Released under the terms of the AGPLv3 or higher.
///|/
#include "WaveOverhangs.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <math.h>
#include <utility>
#include <vector>

#include "Algorithm/RegionExpansion.hpp"
#include "BoundingBox.hpp"
#include "BridgeDetector.hpp"
#include "ClipperUtils.hpp"
#include "ExtrusionEntity.hpp"
#include "ExPolygon.hpp"
#include "Flow.hpp"
#include "Geometry/ConvexHull.hpp"
#include "Line.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "Polyline.hpp"
#include "PrintConfig.hpp"
#include "libslic3r.h"

namespace Slic3r::WaveOverhangs {

namespace detail {

Polygons painted_overhang_zone(const Polygons &island, const Polygons &lower, const Polygons &filled_area, coord_t sliver_radius)
{
    Polygons        zone;
    const ExPolygons painted = union_ex(filled_area);
    for (const ExPolygon &piece : union_ex(diff(island, lower))) {
        if (intersection_ex(ExPolygons{piece}, painted).empty())
            continue;
        if (sliver_radius > 0) {
            const ExPolygons body = opening_ex(ExPolygons{piece}, float(sliver_radius));
            if (!body.empty()) {
                append(zone, intersection(to_polygons(piece), expand(to_polygons(body), 2 * sliver_radius, jtRound, 0.)));
                continue;
            }
        }
        append(zone, to_polygons(piece));
    }
    return zone;
}

Polylines reconnect_polylines(const Polylines &polylines, double limit_distance)
{
    std::vector<Polyline> chains(polylines.begin(), polylines.end());
    std::vector<bool>     alive(chains.size());
    for (size_t i = 0; i < chains.size(); ++i)
        alive[i] = ! chains[i].empty();

    const double limit_sq = limit_distance * limit_distance;
    auto close = [limit_sq](const Point &p1, const Point &p2) {
        return (p1 - p2).cast<double>().squaredNorm() < limit_sq;
    };

    // Repeat until nothing joins any more: a merge changes the end points, so earlier
    // rejected pieces may match now.
    for (bool changed = true; changed;) {
        changed = false;
        for (size_t a = 0; a < chains.size(); ++a) {
            if (! alive[a])
                continue;
            Polyline &base = chains[a];
            for (size_t b = a + 1; b < chains.size(); ++b) {
                if (! alive[b])
                    continue;
                Polyline &next = chains[b];
                if (close(base.last_point(), next.first_point())) {
                    base.append(std::move(next));
                } else if (close(base.last_point(), next.last_point())) {
                    base.points.insert(base.points.end(), next.points.rbegin(), next.points.rend());
                } else if (close(base.first_point(), next.last_point())) {
                    next.append(std::move(base));
                    base = std::move(next);
                    base.reverse();
                } else if (close(base.first_point(), next.first_point())) {
                    base.reverse();
                    base.append(std::move(next));
                    base.reverse();
                } else
                    continue;
                alive[b] = false;
                changed  = true;
            }
        }
    }

    Polylines result;
    for (size_t i = 0; i < chains.size(); ++i)
        if (alive[i])
            result.push_back(std::move(chains[i]));
    return result;
}

// Detect sharp convex corners on an overhang polygon. A vertex is a "corner"
// when its interior angle is below the threshold AND the polygon turns the
// outward (convex) way there. CCW polygons (outer contours) are convex on
// positive turns; holes are wound CW and reverse that. Returns the vertex
// points in scaled coordinates. The caller uses them as seeds for the
// corner reinforcement zone.
Points detect_overhang_corners(const Polygons &polys, double angle_threshold_rad)
{
    Points corners;
    for (const Polygon &poly : polys) {
        const size_t n = poly.points.size();
        if (n < 3) continue;
        const bool is_ccw = poly.is_counter_clockwise();
        for (size_t i = 0; i < n; ++i) {
            const Point &A = poly.points[(i + n - 1) % n];
            const Point &B = poly.points[i];
            const Point &C = poly.points[(i + 1) % n];
            Vec2d v1 = (B - A).cast<double>();
            Vec2d v2 = (C - B).cast<double>();
            if (v1.squaredNorm() < 1. || v2.squaredNorm() < 1.)
                continue;
            const double turn = angle(v1, v2);  // -π .. π
            // For CCW: positive turn is convex (outward). For CW (hole):
            // negative turn is convex-outward-from-the-solid-material.
            const bool convex = is_ccw ? turn > 0. : turn < 0.;
            if (! convex) continue;
            const double interior_angle_rad = M_PI - std::abs(turn);
            if (interior_angle_rad < angle_threshold_rad)
                corners.emplace_back(B);
        }
    }
    return corners;
}

} // namespace detail

namespace {

using detail::reconnect_polylines;
using detail::detect_overhang_corners;

#define EXTRA_PERIMETER_OFFSET_PARAMETERS jtSquare, 0.

template <class Fn>
void for_each_boundary_point(const ExPolygon &expoly, Fn &&fn)
{
    for (const Point &pt : expoly.contour.points)
        fn(pt);
    for (const Polygon &hole : expoly.holes)
        for (const Point &pt : hole.points)
            fn(pt);
}

// Union of disks (radius `radius_scaled`) around each corner point. Used as
// the "reinforcement zone" mask for the corner-aware spacing taper: wave
// fronts that fall inside this mask are emitted at the tighter corner
// spacing, fronts outside are left at normal spacing.
Polygons build_corner_influence(const Points &corners, coord_t radius_scaled)
{
    if (corners.empty() || radius_scaled <= 0)
        return {};
    Polygons disks;
    disks.reserve(corners.size());
    constexpr int disk_sides = 16;  // coarse: it's a mask, not a print path
    for (const Point &c : corners) {
        Polygon disk;
        disk.points.reserve(disk_sides);
        for (int k = 0; k < disk_sides; ++k) {
            const double a = 2.0 * M_PI * double(k) / double(disk_sides);
            disk.points.emplace_back(
                c.x() + coord_t(std::cos(a) * double(radius_scaled)),
                c.y() + coord_t(std::sin(a) * double(radius_scaled)));
        }
        disks.emplace_back(std::move(disk));
    }
    return union_(disks);
}

struct ClosestBoundaryPair {
    Point  a;
    Point  b;
    double distance_sq{ std::numeric_limits<double>::infinity() };
    bool   valid{ false };
};

struct NarrowSplitCandidate {
    Point   a;
    Point   b;
    Point   midpoint;
    double  distance_sq{ std::numeric_limits<double>::infinity() };
    Polygon slit;
};

ClosestBoundaryPair find_closest_boundary_pair(const ExPolygon &a, const ExPolygon &b, const ExPolygon &container)
{
    ClosestBoundaryPair best;

    auto try_pair = [&](const Point &src, const ExPolygon &other, bool src_is_a) {
        Point projected = other.point_projection(src);
        const double distance_sq = (projected - src).cast<double>().squaredNorm();
        if (distance_sq >= best.distance_sq)
            return;

        const Point midpoint = (0.5 * (src.cast<double>() + projected.cast<double>())).cast<coord_t>();
        if (! container.contains(midpoint))
            return;

        best.distance_sq = distance_sq;
        best.valid = true;
        if (src_is_a) {
            best.a = src;
            best.b = projected;
        } else {
            best.a = projected;
            best.b = src;
        }
    };

    for_each_boundary_point(a, [&](const Point &pt) { try_pair(pt, b, true); });
    for_each_boundary_point(b, [&](const Point &pt) { try_pair(pt, a, false); });

    return best;
}

Polygon make_split_slit(const Point &a, const Point &b, coord_t extension, coord_t half_width)
{
    const Vec2d start = a.cast<double>();
    const Vec2d end   = b.cast<double>();
    const Vec2d delta = end - start;
    const double length = delta.norm();
    if (length <= 0.)
        return {};

    const Vec2d dir = delta / length;
    const Vec2d normal(-dir.y(), dir.x());
    const Vec2d extended_start = start - dir * double(extension);
    const Vec2d extended_end   = end + dir * double(extension);
    const Vec2d offset         = normal * double(std::max<coord_t>(1, half_width));

    Polygon slit;
    slit.points = {
        Point((extended_start + offset).cast<coord_t>()),
        Point((extended_end   + offset).cast<coord_t>()),
        Point((extended_end   - offset).cast<coord_t>()),
        Point((extended_start - offset).cast<coord_t>())
    };
    return slit;
}

size_t total_hole_count(const ExPolygons &expolygons)
{
    size_t count = 0;
    for (const ExPolygon &expolygon : expolygons)
        count += expolygon.holes.size();
    return count;
}

bool slit_changes_topology(const ExPolygon &wave_cover, const Polygon &slit)
{
    if (! slit.is_valid())
        return false;

    const ExPolygons split_result = union_ex(diff_ex(ExPolygons{ wave_cover }, Polygons{ slit }));
    return split_result.size() != 1 || total_hole_count(split_result) != wave_cover.holes.size();
}

// The slit starts about one wave spacing wide, so it is never thinner than a wave line.
Polygon make_effective_split_slit(const ExPolygon &wave_cover, const Point &a, const Point &b, coord_t extension, coord_t wave_spacing)
{
    coord_t half_width = wave_spacing / 2 + 1;
    for (int attempt = 0; attempt < 6; ++attempt) {
        Polygon slit = make_split_slit(a, b, extension, half_width);
        if (slit_changes_topology(wave_cover, slit))
            return slit;

        half_width = std::max<coord_t>(half_width + 1, half_width * 2);
    }

    return {};
}

Polygons generate_narrow_split_slits(const ExPolygon &wave_cover, coord_t wave_spacing, coord_t minimum_wave_width)
{
    const coord_t effective_minimum_width = std::max<coord_t>(0, minimum_wave_width);
    if (effective_minimum_width <= 0)
        return {};

    const double max_gap_sq = std::pow(double(effective_minimum_width), 2);
    const coord_t slit_half_width = std::max<coord_t>(1, wave_spacing / 20);
    const coord_t slit_extension  = std::max<coord_t>(slit_half_width, effective_minimum_width);
    const std::array<double, 4> inset_fractions{{ 0.25, 0.5, 0.75, 1.0 }};
    const double duplicate_radius_sq = std::pow(0.5 * double(wave_spacing), 2);
    const size_t original_hole_count = wave_cover.holes.size();

    std::vector<NarrowSplitCandidate> candidates;
    auto append_candidate = [&](const ClosestBoundaryPair &pair) {
        if (! pair.valid || pair.distance_sq > max_gap_sq)
            return;

        NarrowSplitCandidate candidate;
        candidate.a = pair.a;
        candidate.b = pair.b;
        candidate.distance_sq = pair.distance_sq;
        candidate.midpoint = (0.5 * (pair.a.cast<double>() + pair.b.cast<double>())).cast<coord_t>();
        candidate.slit = make_effective_split_slit(wave_cover, pair.a, pair.b, wave_spacing + slit_extension, wave_spacing);
        if (! candidate.slit.is_valid())
            return;

        candidates.push_back(std::move(candidate));
    };

    for (double inset_fraction : inset_fractions) {
        const coord_t inset_depth = std::max<coord_t>(1, coord_t(std::round(inset_fraction * double(wave_spacing))));
        const ExPolygons inset_components = offset_ex(wave_cover, -float(inset_depth), jtRound, 0.);
        const bool component_count_changed = inset_components.size() > 1;
        const bool hole_count_changed = total_hole_count(inset_components) != original_hole_count;
        if (! component_count_changed && ! hole_count_changed)
            continue;

        if (component_count_changed) {
            for (size_t i = 0; i < inset_components.size(); ++i) {
                for (size_t j = i + 1; j < inset_components.size(); ++j) {
                    ClosestBoundaryPair pair = find_closest_boundary_pair(inset_components[i], inset_components[j], wave_cover);
                    append_candidate(pair);
                }
            }
        }

        if (hole_count_changed && ! wave_cover.holes.empty()) {
            ExPolygon outer_boundary;
            outer_boundary.contour = wave_cover.contour;

            for (size_t hole_idx = 0; hole_idx < wave_cover.holes.size(); ++hole_idx) {
                ExPolygon hole_boundary;
                hole_boundary.contour = wave_cover.holes[hole_idx];
                append_candidate(find_closest_boundary_pair(outer_boundary, hole_boundary, wave_cover));

                for (size_t other_hole_idx = hole_idx + 1; other_hole_idx < wave_cover.holes.size(); ++other_hole_idx) {
                    ExPolygon other_hole_boundary;
                    other_hole_boundary.contour = wave_cover.holes[other_hole_idx];
                    append_candidate(find_closest_boundary_pair(hole_boundary, other_hole_boundary, wave_cover));
                }
            }
        }
    }

    if (candidates.empty())
        return {};

    std::sort(candidates.begin(), candidates.end(), [](const NarrowSplitCandidate &lhs, const NarrowSplitCandidate &rhs) {
        return lhs.distance_sq < rhs.distance_sq;
    });

    Polygons slits;
    std::vector<Point> kept_midpoints;
    for (NarrowSplitCandidate &candidate : candidates) {
        bool duplicate = false;
        for (const Point &kept_midpoint : kept_midpoints) {
            if ((candidate.midpoint - kept_midpoint).cast<double>().squaredNorm() <= duplicate_radius_sq) {
                duplicate = true;
                break;
            }
        }

        if (duplicate)
            continue;

        kept_midpoints.push_back(candidate.midpoint);
        slits.push_back(std::move(candidate.slit));
    }

    return slits.empty() ? Polygons{} : union_(slits);
}

Polylines generate_wave_overhang_seeds(const ExPolygon &boundary, const Polygons &anchoring, const coord_t seed_expansion)
{
    if (anchoring.empty())
        return {};

    Polylines seeds;
    for (const Algorithm::WaveSeed &seed : Algorithm::wave_seeds(union_ex(anchoring), ExPolygons{ boundary }, float(seed_expansion), true)) {
        if (seed.boundary == 0 && seed.path.size() >= 2)
            seeds.emplace_back(seed.path);
    }

    if (seeds.empty())
        seeds = intersection_pl(to_polylines(boundary), offset(anchoring, float(seed_expansion), jtRound, 0.));

    return seeds;
}

// When false (default), simple bridge-friendly spans are left alone so the
// slicer's normal bridge pipeline handles them. When true, every detected
// overhang gets wave treatment regardless of bridgeability.
static bool should_generate_waves_for_region(const Polygons &overhang_to_cover,
                                             const ExPolygon &overhang_region,
                                             const Polygons &real_overhang,
                                             const Polygons &anchors,
                                             const Polygons &inset_anchors,
                                             const Flow     &overhang_flow,
                                             bool            use_instead_of_bridges)
{
    if (real_overhang.empty())
        return false;

    if (use_instead_of_bridges)
        return true;

    if (! overhang_region.holes.empty())
        return true;

    const Polygons anchoring = intersection(expand(overhang_to_cover, 1.1 * overhang_flow.scaled_spacing(), jtRound, 0.), inset_anchors);
    const Polygon  anchoring_convex_hull = Geometry::convex_hull(anchoring);
    const double   unbridgeable_area = area(diff(real_overhang, Polygons{ anchoring_convex_hull }));
    const double   unsupported_dist = std::get<1>(detect_bridging_direction(real_overhang, anchors));

    // Prefer the slicer's regular bridge handling when a viable bridge
    // direction exists and the span is mostly convex/covered by anchors.
    return unbridgeable_area >= 0.2 * area(real_overhang) ||
           unsupported_dist >= total_length(real_overhang) * 0.2;
}

void tag_wave_overhang_paths(std::vector<ExtrusionPaths> &wave_paths)
{
    for (ExtrusionPaths &region : wave_paths)
        for (ExtrusionPath &path : region)
            path.wave_overhang = true;
}

// Helper: construct an ExtrusionPath from a polyline + flow/role (Orca API).
static ExtrusionPath make_wave_path(const Polyline &polyline, const Flow &flow)
{
    ExtrusionPath path(erOverhangPerimeter, flow.mm3_per_mm(), flow.width(), flow.height());
    path.polyline = Polyline3(polyline);
    return path;
}

static ExtrusionPath make_wave_path(Polyline &&polyline, const Flow &flow)
{
    ExtrusionPath path(erOverhangPerimeter, flow.mm3_per_mm(), flow.width(), flow.height());
    path.polyline = Polyline3(std::move(polyline));
    return path;
}

void append_wave_fronts(ExtrusionPaths &overhang_region,
                        const Polylines &fronts,
                        const Flow      &wave_flow,
                        coord_t          connector_limit,
                        WaveOverhangPattern wave_pattern)
{
    if (fronts.empty())
        return;

    if (wave_pattern == WaveOverhangPattern::Monotonic) {
        Polylines monotonic_fronts = fronts;  // extrusion_paths_append takes a mutable lvalue
        extrusion_paths_append(overhang_region, monotonic_fronts, erOverhangPerimeter,
                               wave_flow.mm3_per_mm(), wave_flow.width(), wave_flow.height());
        return;
    }

    auto point_at_distance = [](const Polyline &line, double distance) {
        if (line.points.empty())
            return Point{};
        if (distance <= 0. || line.points.size() == 1)
            return line.first_point();

        double walked = 0.;
        for (size_t i = 1; i < line.points.size(); ++i) {
            const Vec2d a = line.points[i - 1].cast<double>();
            const Vec2d b = line.points[i].cast<double>();
            const Vec2d segment = b - a;
            const double segment_length = segment.norm();
            if (segment_length <= 0.)
                continue;
            if (walked + segment_length >= distance) {
                const double t = (distance - walked) / segment_length;
                return Point((a + t * segment).cast<coord_t>());
            }
            walked += segment_length;
        }
        return line.last_point();
    };

    auto support_score = [&point_at_distance](const Polyline &candidate, const ExtrusionPaths &support_paths, coord_t support_reach, coord_t prefix_length) {
        if (support_paths.empty() || candidate.points.size() < 2)
            return -1.;

        const double candidate_length = candidate.length();
        if (candidate_length <= 0.)
            return -1.;

        const double sample_length = std::min(candidate_length, double(std::max<coord_t>(1, prefix_length)));
        const std::array<std::pair<double, double>, 3> samples = {{
            { 0.0,                 3.0 },
            { 0.5 * sample_length, 2.0 },
            { sample_length,       1.0 }
        }};

        double best_score = -1.;
        for (auto it = support_paths.rbegin(); it != support_paths.rend(); ++it) {
            if (it->polyline.points.size() < 2)
                continue;

            double score = 0.;
            for (const auto &[distance_along, weight] : samples) {
                const Point sample = point_at_distance(candidate, distance_along);
                const std::pair<int, Point3> foot = foot_pt(it->polyline.points, Point3(sample));
                const int seg_idx = foot.first;
                if (seg_idx < 0 || size_t(seg_idx + 1) >= it->polyline.points.size())
                    continue;

                const Point a = it->polyline.points[size_t(seg_idx)].to_point();
                const Point b = it->polyline.points[size_t(seg_idx + 1)].to_point();
                const Point foot_2d = foot.second.to_point();
                const bool interior_projection = foot_2d != a && foot_2d != b;
                const double distance_to_support = (sample - foot_2d).cast<double>().norm();
                const double normalized_support = std::max(0.0, 1.0 - distance_to_support / double(std::max<coord_t>(1, support_reach)));

                score += weight * (3.0 * normalized_support + (interior_projection ? 1.5 : 0.2));
            }

            best_score = std::max(best_score, score);
        }

        return best_score;
    };

    ExtrusionPaths support_paths = overhang_region;
    const coord_t support_reach = std::max<coord_t>(wave_flow.scaled_width(), connector_limit);
    const coord_t prefix_length = std::max<coord_t>(wave_flow.scaled_width(), connector_limit / 2);

    for (const Polyline &source_front : fronts) {
        Polyline front = source_front;
        if (front.points.size() < 2)
            continue;

        Polyline reversed = front;
        reversed.reverse();
        const double forward_score = support_score(front, support_paths, support_reach, prefix_length);
        const double reverse_score = support_score(reversed, support_paths, support_reach, prefix_length);
        if (reverse_score > forward_score)
            front.reverse();

        overhang_region.push_back(make_wave_path(front, wave_flow));
        support_paths.push_back(make_wave_path(std::move(front), wave_flow));
    }
}

void append_zig_zag_front_levels(ExtrusionPaths               &overhang_region,
                                 const std::vector<Polylines> &front_levels,
                                 const Flow                   &wave_flow,
                                 coord_t                       connector_limit)
{
    if (front_levels.empty())
        return;

    std::vector<std::vector<bool>> used;
    used.reserve(front_levels.size());
    for (const Polylines &level : front_levels)
        used.emplace_back(level.size(), false);

    const double max_connector_distance_sq = double(connector_limit) * double(connector_limit);

    auto append_or_start = [&](Polyline &&front) {
        if (overhang_region.empty()) {
            overhang_region.push_back(make_wave_path(std::move(front), wave_flow));
            return;
        }

        ExtrusionPath &current = overhang_region.back();
        const double d_keep = (current.last_point() - front.first_point()).cast<double>().squaredNorm();
        const double d_flip = (current.last_point() - front.last_point()).cast<double>().squaredNorm();
        const double best_d = std::min(d_keep, d_flip);

        if (best_d > max_connector_distance_sq) {
            overhang_region.push_back(make_wave_path(std::move(front), wave_flow));
            return;
        }

        if (d_flip < d_keep)
            front.reverse();
        Polyline3 front3(std::move(front));
        if (current.last_point() == front3.first_point().to_point()) {
            for (auto it = front3.points.begin() + 1; it != front3.points.end(); ++it)
                current.polyline.append(*it);
        } else {
            current.polyline.append(std::move(front3));
        }
    };

    std::function<void(size_t, size_t, bool)> follow_branch = [&](size_t level_idx, size_t front_idx, bool reverse_front) {
        used[level_idx][front_idx] = true;
        Polyline current = front_levels[level_idx][front_idx];
        if (current.points.size() < 2)
            return;
        if (reverse_front)
            current.reverse();

        append_or_start(std::move(current));

        for (size_t next_level = level_idx + 1; next_level < front_levels.size(); ++next_level) {
            size_t best_idx = size_t(-1);
            bool   reverse_child = false;
            double best_d = max_connector_distance_sq;

            const Point anchor = overhang_region.back().last_point();
            for (size_t candidate_idx = 0; candidate_idx < front_levels[next_level].size(); ++candidate_idx) {
                if (used[next_level][candidate_idx])
                    continue;

                const Polyline &candidate = front_levels[next_level][candidate_idx];
                if (candidate.points.size() < 2)
                    continue;

                const double d_keep = (anchor - candidate.first_point()).cast<double>().squaredNorm();
                if (d_keep <= best_d) {
                    best_d = d_keep;
                    best_idx = candidate_idx;
                    reverse_child = false;
                }

                const double d_flip = (anchor - candidate.last_point()).cast<double>().squaredNorm();
                if (d_flip <= best_d) {
                    best_d = d_flip;
                    best_idx = candidate_idx;
                    reverse_child = true;
                }
            }

            if (best_idx == size_t(-1) || best_d > max_connector_distance_sq)
                break;

            follow_branch(next_level, best_idx, reverse_child);
            return;
        }
    };

    for (size_t level_idx = 0; level_idx < front_levels.size(); ++level_idx) {
        for (size_t front_idx = 0; front_idx < front_levels[level_idx].size(); ++front_idx) {
            if (! used[level_idx][front_idx])
                follow_branch(level_idx, front_idx, false);
        }
    }
}

} // namespace

GenerateResult generate(const ExPolygons   &overhang_area,
                        const Polygons     &lower_slices_polygons,
                        const CommonParams &params)
{
    const ExPolygons &infill_area = overhang_area;
    if (infill_area.empty())
        return {};

    const int    perimeter_count            = params.perimeter_count;
    const double wave_perimeter_overlap     = params.perimeter_overlap;
    const double minimum_wave_width         = params.minimum_wave_width;
    const WaveOverhangPattern wave_pattern  = params.pattern;
    const double wave_line_spacing          = params.line_spacing;
    const double wave_line_width            = params.line_width;
    const Flow  &overhang_flow              = params.overhang_flow;
    const double scaled_resolution          = params.scaled_resolution;
    const int    max_iterations             = params.max_iterations;
    const double min_new_area_mm2           = params.min_new_area;
    const bool   use_instead_of_bridges     = params.use_instead_of_bridges;
    const bool   corner_taper_enable        = params.corner_taper_enable;
    const double line_spacing_corner_mm     = params.line_spacing_corner;
    const double corner_taper_distance_mm   = params.corner_taper_distance;
    const double corner_angle_threshold_deg = params.corner_angle_threshold;

    const coord_t base_spacing       = overhang_flow.scaled_spacing();
    const Flow    wave_flow          = wave_line_width > 0. ? overhang_flow.with_width(float(wave_line_width)) : overhang_flow;
    const coord_t perimeter_overlap  = std::max<coord_t>(0, wave_perimeter_overlap > 0. ? coord_t(scale_(wave_perimeter_overlap)) : 0);
    const coord_t wave_spacing       = std::max<coord_t>(1, wave_line_spacing > 0. ? coord_t(scale_(wave_line_spacing)) : base_spacing);
    const coord_t min_wave_width     = std::max<coord_t>(0, minimum_wave_width > 0. ? coord_t(scale_(minimum_wave_width)) : 0);

    // Corner-aware spacing taper parameters. The master gate is the user-facing
    // toggle: when corner_taper_enable is false the rest is ignored and the
    // main loop runs unchanged (matches v0.2.x behaviour). When enabled, the
    // taper still self-disables if the values don't make sense: corner
    // spacing must be smaller than main spacing AND the taper distance must
    // be > 0, otherwise there is nothing to densify.
    const coord_t wave_spacing_corner = (corner_taper_enable
                                         && line_spacing_corner_mm > 0.
                                         && line_spacing_corner_mm < wave_line_spacing)
                                        ? std::max<coord_t>(1, coord_t(scale_(line_spacing_corner_mm)))
                                        : wave_spacing;
    const coord_t corner_taper_dist   = (corner_taper_enable && corner_taper_distance_mm > 0.)
                                        ? coord_t(scale_(corner_taper_distance_mm))
                                        : 0;
    const bool    taper_enabled       = corner_taper_enable
                                        && wave_spacing_corner < wave_spacing
                                        && corner_taper_dist > 0;
    // Sub-steps between main wavefronts. Example: main 0.35 mm, corner 0.175 mm
    // -> 2 sub-steps (one intercalated front between each pair of main fronts).
    // Capped at 8 to guard against a pathological corner spacing near zero.
    const int     taper_substeps     = taper_enabled
                                       ? std::min(8, std::max(2, int(std::round(double(wave_spacing) / double(wave_spacing_corner)))))
                                       : 1;
    // Step between sub-fronts: at least the corner spacing, and wide enough that
    // taper_substeps sub-fronts cover the whole main spacing (no gap when the ratio is above 8).
    const coord_t taper_step         = taper_enabled ? std::max<coord_t>(wave_spacing_corner, wave_spacing / taper_substeps) : wave_spacing;
    const double  corner_angle_rad   = std::max(10.0, std::min(179.0, corner_angle_threshold_deg)) * M_PI / 180.0;
    const coord_t anchors_size       = std::min(coord_t(scale_(EXTERNAL_INFILL_MARGIN)), base_spacing * (perimeter_count + 1));
    const coord_t seed_expansion     = std::max<coord_t>(1, base_spacing / 10);
    const coord_t filled_area_regularization = std::max<coord_t>(1, base_spacing / 2);
    const coord_t zig_zag_connector_limit = std::max<coord_t>(wave_spacing, wave_flow.scaled_width()) + perimeter_overlap;
    // Map min_new_area (mm^2) into Clipper's scaled area units. Fall back to the
    // legacy 0.05 * spacing^2 heuristic when the user leaves it at 0.
    const double  min_area_growth    = min_new_area_mm2 > 0.
                                       ? scale_(1.) * scale_(1.) * min_new_area_mm2
                                       : 0.05 * double(wave_spacing) * double(wave_spacing);

    BoundingBox infill_area_bb       = get_extents(infill_area).inflated(SCALED_EPSILON);
    Polygons    optimized_lower      = ClipperUtils::clip_clipper_polygons_with_subject_bbox(lower_slices_polygons, infill_area_bb);
    Polygons    overhangs            = diff(infill_area, optimized_lower);

    if (overhangs.empty())
        return {};

    Polygons anchors             = intersection(infill_area, optimized_lower);
    Polygons inset_anchors       = diff(anchors, expand(overhangs, anchors_size + 0.1 * overhang_flow.scaled_width(), EXTRA_PERIMETER_OFFSET_PARAMETERS));
    Polygons inset_overhang_area = diff(infill_area, inset_anchors);

    std::vector<ExtrusionPaths> wave_paths;
    Polygons                    filled_area;

    const double min_length_scaled = params.min_length_mm > 0. ? scale_(params.min_length_mm) : 0.;
    for (const ExPolygon &overhang : union_ex(to_expolygons(inset_overhang_area))) {
        // Skip overhang pieces whose contour is shorter than the configured minimum.
        if (min_length_scaled > 0. && overhang.contour.length() < min_length_scaled)
            continue;
        Polygons overhang_to_cover = to_polygons(overhang);
        Polygons wave_cover_area   = expand(overhang_to_cover, perimeter_overlap, jtRound, 0.);

        // Corner-influence mask for this overhang. Detected from the overhang
        // contour (the free-air boundary), then dilated into a disk union.
        // Empty when taper is disabled or no sharp corners were found: in
        // that case the inner loop below short-circuits the intercalation.
        Polygons corner_influence;
        if (taper_enabled) {
            Points corners = detect_overhang_corners(overhang_to_cover, corner_angle_rad);
            if (! corners.empty())
                corner_influence = build_corner_influence(corners, corner_taper_dist);
        }
        Polygons real_overhang     = intersection(wave_cover_area, overhangs);
        if (real_overhang.empty())
            wave_cover_area.clear();
        else if (! should_generate_waves_for_region(wave_cover_area, overhang, real_overhang, anchors, inset_anchors, overhang_flow, use_instead_of_bridges))
            wave_cover_area.clear();

        ExtrusionPaths &overhang_region = wave_paths.emplace_back();
        Polygons        filled_overhang_region;

        for (const ExPolygon &wave_cover : union_ex(to_expolygons(wave_cover_area))) {
            ExPolygons split_wave_covers = { wave_cover };
            if (Polygons split_slits = generate_narrow_split_slits(wave_cover, wave_spacing, min_wave_width); ! split_slits.empty())
                split_wave_covers = union_ex(diff_ex(ExPolygons{ wave_cover }, split_slits));

            const Polygons  full_seed_cover_polygons = to_polygons(wave_cover);
            const ExPolygon &full_seed_boundary      = wave_cover;
            Polygons full_anchoring = intersection(expand(full_seed_cover_polygons, 1.1 * base_spacing, jtRound, 0.), inset_anchors);
            if (full_anchoring.empty())
                // Narrow anchor band: the standard inset (anchors_size) swallowed the whole
                // supported area, which happens when the wall band next to the overhang is
                // narrower than the inset margin. Typical case: an inward-growing lip on a
                // thin-walled ring (issue #84). Fall back to the un-inset anchors so the
                // region still gets seeds instead of being silently dropped.
                full_anchoring = intersection(expand(full_seed_cover_polygons, 1.1 * base_spacing, jtRound, 0.), anchors);
            if (full_anchoring.empty())
                // Supports thinner than the wall inset (for example 0.5 mm rails) leave `anchors`
                // empty too. Seed from the raw lower slices so the region is not dropped silently.
                full_anchoring = intersection(expand(full_seed_cover_polygons, 1.1 * base_spacing, jtRound, 0.), optimized_lower);
            const Polylines base_seeds = generate_wave_overhang_seeds(full_seed_boundary, full_anchoring, seed_expansion);

            for (const ExPolygon &split_wave_cover : split_wave_covers) {
                Polygons wave_cover_polygons = to_polygons(split_wave_cover);
                Polylines seeds = base_seeds.empty() ? Polylines{} : intersection_pl(base_seeds, wave_cover_polygons);
                if (seeds.empty())
                    continue;

                Polygons trim_boundary = shrink(wave_cover_polygons, std::max<coord_t>(1, wave_flow.scaled_width() / 2), jtRound, 0.);
                if (trim_boundary.empty())
                    trim_boundary = shrink(wave_cover_polygons, 0.1 * base_spacing);
                if (trim_boundary.empty())
                    trim_boundary = wave_cover_polygons;

                Polygons accumulated_region = intersection(offset(seeds, float(seed_expansion), jtRound, 0., etOpenRound), wave_cover_polygons);
                if (accumulated_region.empty())
                    continue;

                std::vector<Polylines> front_levels;
                double accumulated_area = area(accumulated_region);
                int    iteration        = 0;
                // Per-region flag: only run the taper if there's a corner
                // mask AND the mask actually overlaps the wave cover area.
                const bool taper_region_active = taper_enabled
                    && ! corner_influence.empty()
                    && ! intersection(corner_influence, wave_cover_polygons).empty();
                for (;;) {
                    if (max_iterations > 0 && iteration >= max_iterations)
                        break;
                    ++iteration;

                    // Intercalated corner-only fronts, emitted BEFORE the main
                    // advance step so they sit between the previous main front
                    // and the next one. Each sub-step s ∈ [1..substeps-1]
                    // offsets by s * corner_spacing from the current
                    // accumulated_region, clipped to the corner-influence mask
                    // so only the reinforced zone gets the extra density.
                    if (taper_region_active) {
                        for (int sub = 1; sub < taper_substeps; ++sub) {
                            const coord_t sub_offset = coord_t(std::int64_t(sub) * std::int64_t(taper_step));
                            Polygons sub_region = intersection(
                                offset(accumulated_region, float(sub_offset), jtRound, 0.),
                                wave_cover_polygons);
                            if (sub_region.empty()) continue;
                            Polylines sub_fronts = intersection_pl(to_polylines(sub_region), trim_boundary);
                            sub_fronts = intersection_pl(sub_fronts, corner_influence);
                            for (Polyline &front : sub_fronts)
                                front.simplify(std::min(0.05 * double(taper_step), scaled_resolution));
                            sub_fronts.erase(
                                std::remove_if(sub_fronts.begin(), sub_fronts.end(),
                                               [](const Polyline &front) { return front.points.size() < 2; }),
                                sub_fronts.end());
                            sub_fronts = reconnect_polylines(sub_fronts, taper_step);
                            if (! sub_fronts.empty())
                                front_levels.emplace_back(std::move(sub_fronts));
                        }
                    }

                    Polygons next_region = intersection(offset(accumulated_region, float(wave_spacing), jtRound, 0.), wave_cover_polygons);
                    if (next_region.empty())
                        break;

                    double next_area = area(next_region);
                    if (next_area <= accumulated_area + min_area_growth)
                        break;

                    Polylines fronts = intersection_pl(to_polylines(next_region), trim_boundary);
                    for (Polyline &front : fronts)
                        front.simplify(std::min(0.05 * wave_spacing, scaled_resolution));
                    fronts.erase(
                        std::remove_if(fronts.begin(), fronts.end(), [](const Polyline &front) { return front.points.size() < 2; }),
                        fronts.end());
                    fronts = reconnect_polylines(fronts, wave_spacing);

                    if (! fronts.empty())
                        front_levels.emplace_back(std::move(fronts));

                    accumulated_region = std::move(next_region);
                    accumulated_area   = next_area;
                }

                if (! front_levels.empty()) {
                    ExtrusionPaths split_region_paths;
                    if (wave_pattern == WaveOverhangPattern::ZigZag) {
                        append_zig_zag_front_levels(split_region_paths, front_levels, wave_flow, zig_zag_connector_limit);
                    } else {
                        Polylines collected_fronts;
                        for (const Polylines &level : front_levels)
                            collected_fronts.insert(collected_fronts.end(), level.begin(), level.end());
                        append_wave_fronts(split_region_paths, collected_fronts, wave_flow, zig_zag_connector_limit, wave_pattern);
                    }
                    if (! split_region_paths.empty()) {
                        append(overhang_region, split_region_paths);
                        append(filled_overhang_region, accumulated_region);
                    }
                }
            }
        }

        overhang_region.erase(
            std::remove_if(overhang_region.begin(), overhang_region.end(), [](const ExtrusionPath &path) { return path.empty(); }),
            overhang_region.end());
        filled_overhang_region = union_(filled_overhang_region);
        if (! filled_overhang_region.empty())
            append(filled_area, filled_overhang_region);
        if (overhang_region.empty())
            wave_paths.pop_back();
    }

    tag_wave_overhang_paths(wave_paths);
    GenerateResult result;
    result.paths    = std::move(wave_paths);
    result.residual = union_safety_offset(closing_ex(filled_area, float(filled_area_regularization), jtRound, 0.));
    return result;
}

} // namespace Slic3r::WaveOverhangs
