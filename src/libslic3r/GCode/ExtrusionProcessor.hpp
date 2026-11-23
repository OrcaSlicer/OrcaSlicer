#ifndef slic3r_ExtrusionProcessor_hpp_
#define slic3r_ExtrusionProcessor_hpp_

// This algorithm is copied from PrusaSlicer, original author is Pavel Mikus(pavel.mikus.mail@seznam.cz)

#include "../AABBTreeLines.hpp"
//#include "../SupportSpotsGenerator.hpp"
#include "../libslic3r.h"
#include "../ExtrusionEntity.hpp"
#include "../Layer.hpp"
#include "../Point.hpp"
#include "../SVG.hpp"
#include "../BoundingBox.hpp"
#include "../Polygon.hpp"
#include "../ClipperUtils.hpp"
#include "../Flow.hpp"
#include "../Config.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "../Circle.hpp"
#include "libslic3r/GCode/OverhangMetadata.hpp"

#include <Eigen/Core>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <limits>
#include <memory>
#include <numeric>
#include <unordered_map>
#include <utility>
#include <vector>

namespace Slic3r {

template<int Dim> struct ExtendedPoint
{
    Eigen::Matrix<double, Dim, 1, Eigen::DontAlign> position;
    float distance;
    float curvature;
};

// A KNOWN_DISTANCES functor that knows no distances, so every input point is queried.
struct NoKnownDistances
{
    template<typename P> const double *operator()(const P &) const { return nullptr; }
};

template<bool SCALED_INPUT, bool ADD_INTERSECTIONS, bool PREV_LAYER_BOUNDARY_OFFSET, bool SIGNED_DISTANCE, bool CURVATURE = true,
         typename POINTS, typename L, typename KNOWN_DISTANCES = NoKnownDistances>
std::vector<ExtendedPoint<L::Dim>> estimate_points_properties(const POINTS&                           input_points,
                                                              const AABBTreeLines::LinesDistancer<L>& unscaled_prev_layer,
                                                              float                                   flow_width,
                                                              float                                   max_line_length = -1.0f,
                                                              float                                   min_distance    = -1.0f,
                                                              // Speed an overhang distance prints at. Without it, interior sampling
                                                              // is skipped and every line over 4mm is split.
                                                              const std::function<float(float)>&      distance_to_speed = {},
                                                              // Overlap (1 - distance / flow_width) at or below which the overhang
                                                              // fan switches on; negative when the fan does not depend on overlap.
                                                              float                                   fan_overlap_threshold = -1.0f,
                                                              // Returns an input point's signed distance if already known, else nullptr.
                                                              const KNOWN_DISTANCES&                  known_distance = KNOWN_DISTANCES{},
                                                              bool                                    preserve_speedups = false)
{
    bool   looped     = input_points.front() == input_points.back();
    std::function<size_t(size_t,size_t)> get_prev_index = [](size_t idx, size_t count) {
        if (idx > 0) {
            return idx - 1;
        } else
            return idx;
    };
    if (looped) {
        get_prev_index = [](size_t idx, size_t count) {
            if (idx == 0)
                idx = count;
            return --idx;
        };
    };
    std::function<size_t(size_t,size_t)> get_next_index = [](size_t idx, size_t size) {
        if (idx + 1 < size) {
            return idx + 1;
        } else
            return idx;
    };
    if (looped) {
        get_next_index = [](size_t idx, size_t count) {
            if (++idx == count)
                idx = 0;
            return idx;
        };
    };

    using P = typename POINTS::value_type;
    // ORCA:
    // minimum spacing threshold for any newly generated points
    // Setting the minimum spacing to be 25% of the flow width ensures the points are spaced far enough apart
    // to avoid micro stutters while the movement of the print head is still fine-grained enough to maintain
    // print quality.
    double min_spacing = flow_width*0.25;

    using AABBScalar = typename AABBTreeLines::LinesDistancer<L>::Scalar;
    using Vec        = Eigen::Matrix<double, L::Dim, 1, Eigen::DontAlign>;
    if (input_points.empty())
        return {};
    float boundary_offset = PREV_LAYER_BOUNDARY_OFFSET ? 0.5 * flow_width : 0.0f;
    auto  maybe_unscale   = [](const P& p) -> Vec { return SCALED_INPUT ? unscaled(p) : p.template cast<double>(); };

    using Distance = typename AABBTreeLines::LinesDistancer<L>::Floating;
    auto input_distance = [&unscaled_prev_layer, &known_distance](const P &input, const Vec &position) -> Distance {
        if (const double *known = known_distance(input))
            return Distance(*known);
        auto [distance, nearest_line, x] = unscaled_prev_layer.template distance_from_lines_extra<SIGNED_DISTANCE>(
            position.template cast<AABBScalar>());
        return distance;
    };

    std::vector<ExtendedPoint<L::Dim>> points;
    points.reserve(input_points.size() * (ADD_INTERSECTIONS ? 1.5 : 1));

    {
        ExtendedPoint<L::Dim> start_point{maybe_unscale(input_points.front())};
        start_point.distance = input_distance(input_points.front(), start_point.position) + boundary_offset;
        points.push_back(start_point);
    }
    for (size_t i = 1; i < input_points.size(); i++) {
        ExtendedPoint<L::Dim> next_point{maybe_unscale(input_points[i])};
        next_point.distance = input_distance(input_points[i], next_point.position) + boundary_offset;

        // Intersection handling
        if (ADD_INTERSECTIONS &&
            ((points.back().distance > boundary_offset + EPSILON) != (next_point.distance > boundary_offset + EPSILON))) {
            const ExtendedPoint<L::Dim>& prev_point    = points.back();
            auto                         intersections = unscaled_prev_layer.template intersections_with_line<true>(
                L{prev_point.position.template cast<AABBScalar>(), next_point.position.template cast<AABBScalar>()});
            for (const auto &intersection : intersections) {
                ExtendedPoint<L::Dim> p{};
                p.position = intersection.first.template cast<double>();
                p.distance = boundary_offset;
                // ORCA: Filter out points that are introduced at intersections if their distance from the previous or next point is not meaningful
                if ((p.position - prev_point.position).norm() > min_spacing &&
                    (next_point.position - p.position).norm() > min_spacing) {
                    points.push_back(p);
                }
            }
        }
        points.push_back(next_point);
    }

    // ORCA: How an overhang distance prints, which is what the passes below compare. A segment is printed at the lower
    // of the speeds at its two ends, and with the overhang fan on if the overlap at either end turns it on. A point
    // added to a path can therefore only change the G-code where it prints at a different speed or fan state from the
    // points either side of it, and the passes below add points there and nowhere else.
    const float width_inv = 1.f / flow_width;
    // Whether an overhang distance turns the overhang fan on. The overlap test check_overhang_fan applies in GCode.cpp.
    auto fan_on = [fan_overlap_threshold, width_inv](float distance) {
        return fan_overlap_threshold >= 0.f && 1.f - distance * width_inv <= fan_overlap_threshold;
    };
    // Whether two overhang distances are interchangeable ie have the same speed (beyond a 1mm/sec threshold that gcode.cpp filters out on) 
    // and the same fan state.
    auto same_speed_and_fan = [&distance_to_speed, &fan_on](float a, float b) {
        return std::abs(distance_to_speed(a) - distance_to_speed(b)) <= 1.f && fan_on(a) == fan_on(b);
    };
    // Whether the first overhang distance prints slower than the second, beyond the 1mm/sec gcode.cpp tolerance, or turns the overhang
    // fan on where the second does not. Against a supported point (overhang distance 0) it tells whether an end is
    // affected by the overhang.
    auto slower_or_cooled = [&distance_to_speed, &fan_on](float a, float b) {
        return distance_to_speed(a) < distance_to_speed(b) - 1.f || (fan_on(a) && !fan_on(b));
    };
    // Whether an overhang distance prints faster than a supported point, beyond the 1mm/sec gcode.cpp tolerance.
    auto speeds_up = [&distance_to_speed](float distance) {
        return distance_to_speed(distance) > distance_to_speed(0.f) + 1.f;
    };

    // ORCA: Interior sampling
    // The passes below infer the support under a span from its endpoints alone, so a part that is supported
    // differently from both ends is invisible to them. The outer perimeter of an overhang whose ends are supported by
    // reads as supported along its whole length. Probe the interior, keep the samples the endpoint interpolation fails to predict, 
    // and bisect either side of each one, so a span that is only partly unsupported gets points where its support actually changes 
    // instead of one reading being spread across all of it.
    // Probe when the path can slow down, speed up or switch the fan. The speed callback tells
    // which samples would change the G-code.
    if (PREV_LAYER_BOUNDARY_OFFSET && ADD_INTERSECTIONS && distance_to_speed && (min_distance > 0 || fan_overlap_threshold >= 0.f || preserve_speedups)) {
        // Probe at least this densely before treating matching samples as evidence that a span is uniform. The
        // segmentation pass below splits a slowdown only on lines of 2mm or more, and every pass here drops points
        // closer together than min_spacing, so finer discovery would not produce a more precise transition. A
        // speed-up only the middle of a shorter line reads goes unseen, and that line prints at its ends' speed.
        const double max_probe_spacing = std::max(2., 4. * min_spacing);
        // A backstop for that length test, which on a non-finite length would never be met.
        constexpr int max_bisection_depth = 10;

        // Part of a segment still to bisect: its positions along the segment and bisections left.
        struct Subspan { double t0, t1; int depth; };

        std::vector<ExtendedPoint<L::Dim>>    sampled_points; // Populated lazily, on the first insertion
        std::vector<std::pair<double, float>> interior;       // Samples of one segment, keyed by position along it
        std::vector<Subspan>                  pending;

        for (size_t point_idx = 0; point_idx + 1 < points.size(); ++point_idx) {
            const ExtendedPoint<L::Dim>& curr     = points[point_idx];
            const ExtendedPoint<L::Dim>& next     = points[point_idx + 1];
            const Vec                    step     = next.position - curr.position;
            const double                 line_len = step.norm();

            interior.clear();
            if (line_len >= max_probe_spacing)
                pending.push_back({0., 1., max_bisection_depth});

            while (!pending.empty()) {
                const Subspan subspan = pending.back();
                pending.pop_back();
                if (subspan.depth <= 0 || (subspan.t1 - subspan.t0) * line_len < max_probe_spacing)
                    continue;

                const double t = 0.5 * (subspan.t0 + subspan.t1);
                auto [distance, nearest_line, x] = unscaled_prev_layer.template distance_from_lines_extra<SIGNED_DISTANCE>(
                    (curr.position + t * step).template cast<AABBScalar>());
                const float sampled = float(distance + boundary_offset);

                interior.emplace_back(t, sampled);
                pending.push_back({subspan.t0, t, subspan.depth - 1});
                pending.push_back({t, subspan.t1, subspan.depth - 1});
            }

            if (!interior.empty()) {
                std::sort(interior.begin(), interior.end(),
                          [](const std::pair<double, float>& l, const std::pair<double, float>& r) { return l.first < r.first; });
                // Coarse probing keeps every sample it took until this pass can see which ones bracket a speed or
                // fan transition. Matching samples cannot be discarded during discovery: one may be the last
                // supported point before a narrow unsupported pocket found by a later probe.
                size_t kept = 0;
                for (size_t i = 0; i < interior.size(); ++i) {
                    const float sample    = interior[i].second;
                    const bool  at_start  = kept == 0;                     // Nothing kept yet, so the segment's own start precedes it
                    const bool  at_end    = i + 1 == interior.size();      // And nothing follows the last sample but the segment's end
                    const float before    = at_start ? curr.distance : interior[kept - 1].second;
                    const float after     = at_end ? next.distance : interior[i + 1].second;
                    // Retain interior slowdowns, fan switches and speed-ups. Supported samples
                    // between slow corners still rely on the endpoint segmentation below.
                    const bool speedup = preserve_speedups && speeds_up(sample);
                    const bool worth_before = !same_speed_and_fan(sample, before) && (!at_start || slower_or_cooled(sample, before) || speedup);
                    const bool worth_after  = !same_speed_and_fan(sample, after) && (!at_end || slower_or_cooled(sample, after) || speedup);
                    if (worth_before || worth_after)
                        interior[kept++] = interior[i];
                }
                interior.resize(kept);
            }

            if (!interior.empty() && sampled_points.empty()) {
                sampled_points.reserve(points.size() + 8);
                sampled_points.assign(points.begin(), points.begin() + point_idx + 1);
            }
            if (!sampled_points.empty()) {
                // Only a sub-span of max_probe_spacing or more is ever bisected, so these sit at least
                // 2 * min_spacing apart, and need none of the filtering the passes either side of this one do.
                for (const auto& [t, distance] : interior)
                    sampled_points.push_back({curr.position + t * step, distance});
                sampled_points.push_back(next);
            }
        }
        if (!sampled_points.empty())
            points = std::move(sampled_points);
    }

    // Segmentation handling
    if (PREV_LAYER_BOUNDARY_OFFSET && ADD_INTERSECTIONS) {
        std::vector<ExtendedPoint<L::Dim>> new_points;
        new_points.reserve(points.size() * 2);
        new_points.push_back(points.front());
        for (int point_idx = 0; point_idx < int(points.size()) - 1; ++point_idx) {
            const ExtendedPoint<L::Dim>& curr = points[point_idx];
            const ExtendedPoint<L::Dim>& next = points[point_idx + 1];

            if ((curr.distance > -boundary_offset && curr.distance < boundary_offset + 2.0f) ||
                (next.distance > -boundary_offset && next.distance < boundary_offset + 2.0f)) {
                double line_len = (next.position - curr.position).norm();

                // ORCA: A line prints as slow as its slower end and is cooled if either end is, so an overhang at one
                // end would otherwise slow down or cool the whole line. Split the line so that only the part beside
                // that end prints that way, if the line is reasonably long (2mm or more) and at least one end prints
                // slower or cooled compared with a supported point (overhang distance 0). Deciding on how the end
                // prints, rather than on its overhang distance against min_distance, also catches an end whose overhang
                // distance is exactly where the slowdown begins, such as an outline crossing at half a line width.
                // Speed-up transitions also need cuts to separate faster spans from supported ones. A line where only
                // one end speeds up needs them under 2mm too, wherever it leaves room for a cut: a stretch prints fast
                // only between two fast readings, so a speed-up read at a single point, such as the probe in the middle
                // of a short wall with supported ends, would otherwise print at its neighbours' speed.
                // Without distance_to_speed, split every line over 4mm.
                const bool speed_changes = distance_to_speed && preserve_speedups &&
                                           !same_speed_and_fan(curr.distance, next.distance);
                const bool split_line = distance_to_speed ?
                    (line_len >= 2.f && (slower_or_cooled(curr.distance, 0.f) || slower_or_cooled(next.distance, 0.f) ||
                                         speed_changes)) ||
                        (speed_changes && speeds_up(curr.distance) != speeds_up(next.distance)) :
                    line_len > 4.0f;
                if (split_line) {
                    // Each end's piece is that end's overhang distance plus 1.5 line widths (3 * boundary_offset) long:
                    // a0 ends the piece beside curr, a1 starts the piece beside next.
                    double a0 = std::clamp((curr.distance + 3 * boundary_offset) / line_len, 0.0, 1.0);
                    double a1 = std::clamp(1.0f - (next.distance + 3 * boundary_offset) / line_len, 0.0, 1.0);
                    double t0 = std::min(a0, a1);
                    double t1 = std::max(a0, a1);

                    // Up to two cut points, in order along the line. Each takes its own overhang distance, so every
                    // piece prints by the overhang distances at its own two ends. t0 >= 1 or t1 <= 0 falls on the
                    // line's own end, so there is no cut. A cut closer than min_spacing to either end of the line is
                    // not meaningful and is filtered out (#6714).
                    ExtendedPoint<L::Dim> cut[2]{};
                    bool                  keep[2] = {false, false};
                    for (int k = 0; k < 2; ++k) {
                        const double t = k == 0 ? t0 : t1;
                        if (k == 0 ? t >= 1.0 : t <= 0.0)
                            continue;
                        const Vec p                  = curr.position + t * (next.position - curr.position);
                        auto [p_dist, p_near_l, p_x] = unscaled_prev_layer.template distance_from_lines_extra<SIGNED_DISTANCE>(
                            p.template cast<AABBScalar>());
                        cut[k].position = p;
                        cut[k].distance = float(p_dist + boundary_offset);
                        keep[k] = (p - curr.position).norm() > min_spacing && (next.position - p).norm() > min_spacing;
                    }
                    if (distance_to_speed) {
                        // Only keep a cut that changes the G-code: one that prints differently from at least one of the
                        // points either side of it, which are the line's ends or the other cut where that is kept. A cut
                        // that prints like both would only split a move into two identical ones.
                        if (keep[0])
                            keep[0] = !same_speed_and_fan(cut[0].distance, curr.distance) ||
                                      !same_speed_and_fan(cut[0].distance, keep[1] ? cut[1].distance : next.distance);
                        if (keep[1])
                            keep[1] = !same_speed_and_fan(cut[1].distance, keep[0] ? cut[0].distance : curr.distance) ||
                                      !same_speed_and_fan(cut[1].distance, next.distance);
                        // Two cuts closer together than min_spacing would leave a micro segment between them, so only
                        // one is kept: the one that matters more, so that the line prints the same whichever way it
                        // runs. First comes a cut that slows down or turns the fan on, and of two such the one that
                        // turns the fan on, then the slower one; then a speed-up, the faster of two. Of two that print
                        // alike, the first is kept.
                        if (keep[0] && keep[1] && (cut[1].position - cut[0].position).norm() <= min_spacing) {
                            auto rank = [&](float distance) {
                                return slower_or_cooled(distance, 0.f) ? 2 :
                                       preserve_speedups && speeds_up(distance) ? 1 : 0;
                            };
                            const int   rank0  = rank(cut[0].distance);
                            const int   rank1  = rank(cut[1].distance);
                            const bool  fan0   = fan_on(cut[0].distance);
                            const bool  fan1   = fan_on(cut[1].distance);
                            const float speed0 = distance_to_speed(cut[0].distance);
                            const float speed1 = distance_to_speed(cut[1].distance);
                            const bool  second_matters_more =
                                rank1 != rank0 ? rank1 > rank0 :
                                rank1 == 2     ? (fan1 != fan0 ? fan1 : speed1 < speed0 - 1.f) :
                                                 rank1 == 1 && speed1 > speed0 + 1.f;
                            if (second_matters_more) {
                                keep[0] = false;
                                // Without the first cut, the second lies between the line's two ends.
                                keep[1] = !same_speed_and_fan(cut[1].distance, curr.distance) ||
                                          !same_speed_and_fan(cut[1].distance, next.distance);
                            } else
                                keep[1] = false;
                        }
                    }
                    for (int k = 0; k < 2; ++k)
                        if (keep[k])
                            new_points.push_back(cut[k]);
                }
            }
            new_points.push_back(next);
        }
        points = std::move(new_points);
    }

    // Maximum line length handling
    if (max_line_length > 0) {
        std::vector<ExtendedPoint<L::Dim>> new_points;
        new_points.reserve(points.size() * 2);
        {
            for (size_t i = 0; i + 1 < points.size(); i++) {
                const ExtendedPoint<L::Dim>& curr = points[i];
                const ExtendedPoint<L::Dim>& next = points[i + 1];
                new_points.push_back(curr);
                double len             = (next.position - curr.position).squaredNorm();
                double t               = sqrt((max_line_length * max_line_length) / len);
                size_t new_point_count = 1.0 / t;
                for (size_t j = 1; j < new_point_count + 1; j++) {
                    Vec pos    = curr.position * (1.0 - j * t) + next.position * (j * t);
                    auto [p_dist, p_near_l,
                          p_x] = unscaled_prev_layer.template distance_from_lines_extra<SIGNED_DISTANCE>(pos.template cast<AABBScalar>());
                    ExtendedPoint<L::Dim> new_p{};
                    new_p.position = pos;
                    new_p.distance = float(p_dist + boundary_offset);
                    
                    // ORCA: Filter out points that are introduced if their distance from the previous or next point is not meaningful
                    if ((pos - curr.position).norm() > min_spacing && (next.position - pos).norm() > min_spacing) {
                        new_points.push_back(new_p);
                    }
                }
            }
            new_points.push_back(points.back());
        }
        points = std::move(new_points);
    }

    if constexpr (!CURVATURE)
        return points;

    // Curvature calculation
    float accumulated_distance = 0;
    std::vector<float> distances_for_curvature(points.size());
    for (size_t point_idx = 0; point_idx < points.size(); ++point_idx) {
        const ExtendedPoint<L::Dim>& a = points[point_idx];
        const ExtendedPoint<L::Dim>& b = points[get_prev_index(point_idx, points.size())];

        distances_for_curvature[point_idx] = (b.position - a.position).norm();
        accumulated_distance += distances_for_curvature[point_idx];
    }

    if (accumulated_distance > EPSILON)
        for (float window_size : {3.0f, 9.0f, 16.0f}) {
            for (int point_idx = 0; point_idx < int(points.size()); ++point_idx) {
                ExtendedPoint<L::Dim>& current = points[point_idx];

                Vec back_position = current.position;
                {
                    size_t back_point_index = point_idx;
                    float  dist_backwards   = 0;
                    while (dist_backwards < window_size * 0.5 && back_point_index != get_prev_index(back_point_index, points.size())) {
                        float line_dist = distances_for_curvature[get_prev_index(back_point_index, points.size())];
                        if (dist_backwards + line_dist > window_size * 0.5) {
                            back_position = points[back_point_index].position +
                                            (window_size * 0.5 - dist_backwards) *
                                                (points[get_prev_index(back_point_index, points.size())].position -
                                                 points[back_point_index].position)
                                                    .normalized();
                            dist_backwards += window_size * 0.5 - dist_backwards + EPSILON;
                        } else {
                            dist_backwards += line_dist;
                            back_point_index = get_prev_index(back_point_index, points.size());
                        }
                    }
                }

                Vec front_position = current.position;
                {
                    size_t front_point_index = point_idx;
                    float  dist_forwards     = 0;
                    while (dist_forwards < window_size * 0.5 && front_point_index != get_next_index(front_point_index, points.size())) {
                        float line_dist = distances_for_curvature[front_point_index];
                        if (dist_forwards + line_dist > window_size * 0.5) {
                            front_position = points[front_point_index].position +
                                             (window_size * 0.5 - dist_forwards) *
                                                 (points[get_next_index(front_point_index, points.size())].position -
                                                  points[front_point_index].position)
                                                     .normalized();
                            dist_forwards += window_size * 0.5 - dist_forwards + EPSILON;
                        } else {
                            dist_forwards += line_dist;
                            front_point_index = get_next_index(front_point_index, points.size());
                        }
                    }
                }

                float new_curvature = angle((current.position - back_position).template head<2>(),
                                            (front_position - current.position).template head<2>()) /
                                      window_size;
                if (abs(current.curvature) < abs(new_curvature)) {
                    current.curvature = new_curvature;
                }
            }
        }

    return points;
}

struct Point3Hash
{
    size_t operator()(const Vec3crd &pt) const noexcept { return size_t(((89 * 31 + int64_t(pt.x())) * 31 + pt.y()) * 31 + pt.z()); }
};

// The trees of the layer below an object layer, and the signed distances from the layer's perimeter and bridge
// vertices to that layer's outline, computed for ExtrusionQualityEstimator ahead of the G-code generator.
struct PrecomputedOverhangLayer
{
    const PrintObject                                               *object{nullptr};
    const Layer                                                     *layer{nullptr};
    std::shared_ptr<const AABBTreeLines::LinesDistancer<Linef3>>     lower_boundaries;
    std::shared_ptr<const AABBTreeLines::LinesDistancer<CurledLine>> lower_curled_lines;
    std::unordered_map<Point3, double, Point3Hash>                   distances;
    // Orca: The printed footprint of the layer below, for the opt-in infill overhang metadata.
    std::shared_ptr<const AABBTreeLines::LinesDistancer<Linef3>>     lower_infill_footprint;
    // Orca: The outline of the layer itself, for the opt-in wall overhang metadata.
    std::shared_ptr<const AABBTreeLines::LinesDistancer<Linef3>>     boundaries;
};

// Orca: Overhang metadata measures infill against the material actually printed below it. Slice outlines include the
// empty space inside sparse infill, so use the widths of the layer's extrusion paths instead.
inline std::shared_ptr<const AABBTreeLines::LinesDistancer<Linef3>> infill_support_footprint(const Layer *layer)
{
    Polygons covered;
    const auto add_path = [&covered](const ExtrusionPath &path) {
        if (!path.is_force_no_extrusion() && path.mm3_per_mm > 0.0 && path.width > EPSILON)
            path.polygons_covered_by_width(covered, 0.f);
    };
    if (layer != nullptr)
        for (const LayerRegion *region : layer->regions()) {
            for_each_extrusion_path(region->perimeters, add_path);
            for_each_extrusion_path(region->fills, add_path);
        }
    return std::make_shared<const AABBTreeLines::LinesDistancer<Linef3>>(to_unscaled_linesf3(union_ex(covered)));
}

// `layer` must have a layer below it. `speed_data` computes what the speed and fan estimate needs: the distances, and
// the curled-edge tree unless `curled_lines` says no region of `layer` slows down for curled perimeters. `metadata`
// computes what overhang metadata needs: the layer's own outline and the printed footprint below it.
inline PrecomputedOverhangLayer precompute_overhang_layer(const PrintObject *object, const Layer &layer, bool curled_lines = true,
                                                          bool metadata = false, bool speed_data = true)
{
    using Boundaries = AABBTreeLines::LinesDistancer<Linef3>;
    PrecomputedOverhangLayer out{object, &layer,
                                 std::make_shared<const Boundaries>(to_unscaled_linesf3(layer.lower_layer->lslices)),
                                 speed_data && curled_lines ?
                                     std::make_shared<const AABBTreeLines::LinesDistancer<CurledLine>>(layer.lower_layer->curled_lines) :
                                     nullptr,
                                 {},
                                 metadata ? infill_support_footprint(layer.lower_layer) : nullptr,
                                 metadata ? std::make_shared<const Boundaries>(to_unscaled_linesf3(layer.lslices)) : nullptr};
    if (!speed_data)
        return out;
    const Boundaries &lower = *out.lower_boundaries;
    auto add_path = [&out, &lower](const ExtrusionPath &path) {
        if (!is_bridge(path.role()) && !is_perimeter(path.role()))
            return;
        for (const Point3 &point : path.polyline.points)
            if (auto [it, inserted] = out.distances.try_emplace(point, 0.); inserted) {
                const Eigen::Matrix<double, 3, 1, Eigen::DontAlign> position = unscaled(point);
                auto [distance, nearest_line, x] = lower.distance_from_lines_extra<true>(position.cast<double>());
                it->second = distance;
            }
    };
    for (const LayerRegion *region : layer.regions()) {
        for_each_extrusion_path(region->perimeters, add_path);
        for_each_extrusion_path(region->fills, add_path);
    }
    return out;
}

struct ProcessedPoint
{
    Point3 p;
    float speed = 1.0f;
    float overlap = 1.0f;
};

class ExtrusionQualityEstimator
{
    using Boundaries   = AABBTreeLines::LinesDistancer<Linef3>;
    using CurledLines  = AABBTreeLines::LinesDistancer<CurledLine>;
    std::unordered_map<const PrintObject*, std::shared_ptr<const Boundaries>>  prev_layer_boundaries;
    std::unordered_map<const PrintObject*, std::shared_ptr<const Boundaries>>  next_layer_boundaries;
    std::unordered_map<const PrintObject*, std::shared_ptr<const CurledLines>> prev_curled_extrusions;
    // The layers the trees above are built from, and the layers prepared last.
    std::unordered_map<const PrintObject*, const Layer*>                      prev_layer_sources;
    std::unordered_map<const PrintObject*, const Layer*>                      last_prepared_layers;
    std::vector<PrecomputedOverhangLayer>                                     precomputed_layers;
    // Orca: Infill support footprints by the layer they describe, built at most once per printed layer.
    std::unordered_map<const Layer*, std::shared_ptr<const Boundaries>>        infill_footprints;
    const PrintObject                                                        *current_object;

    const PrecomputedOverhangLayer *precomputed_for(const PrintObject *object) const
    {
        auto it = std::find_if(precomputed_layers.begin(), precomputed_layers.end(),
                               [object](const PrecomputedOverhangLayer &layer) { return layer.object == object; });
        return it == precomputed_layers.end() ? nullptr : &*it;
    }

    template<typename T> static const T &or_empty(const std::shared_ptr<const T> &tree)
    {
        static const T empty;
        return tree ? *tree : empty;
    }

    // The lower layer's outline, built on first use when prepare_for_lower_layer() was not handed one: a layer with
    // nothing to measure never needs it. prepare_for_new_layer() always builds it.
    const Boundaries &lower_outline()
    {
        auto &tree = prev_layer_boundaries[current_object];
        const Layer *lower = prev_layer_sources[current_object];
        if (!tree && lower != nullptr)
            tree = std::make_shared<const Boundaries>(to_unscaled_linesf3(lower->lslices));
        return or_empty(tree);
    }

    // Build the current contour only when opt-in preview metadata needs it.
    const Boundaries &current_boundaries()
    {
        auto &tree = next_layer_boundaries[current_object];
        const Layer *layer = last_prepared_layers[current_object];
        if (!tree && layer != nullptr)
            tree = std::make_shared<const Boundaries>(to_unscaled_linesf3(layer->lslices));
        return or_empty(tree);
    }

    struct BoundaryProjection
    {
        double signed_distance;
        size_t line_id;
        Vec3d position;
    };

    // Orca: Resolve corner ties in favor of a contour segment parallel to the extrusion. Pure nearest
    // distance may associate a horizontal move with an adjacent vertical edge and report that edge's
    // layer-to-layer displacement instead of the displacement of the wall being printed.
    BoundaryProjection boundary_projection_at(const AABBTreeLines::LinesDistancer<Linef3> &boundaries,
                                               const Vec3d &position, float width,
                                               const Vec2d &path_direction)
    {
        auto [signed_distance, line_id, boundary_position] =
            boundaries.distance_from_lines_extra<true>(position);
        constexpr size_t no_line = size_t(-1);
        const double direction_length = path_direction.norm();
        if (line_id == no_line || direction_length <= EPSILON)
            return {signed_distance, line_id, boundary_position};

        const Vec2d unit_direction = path_direction / direction_length;
        double best_score = std::numeric_limits<double>::infinity();
        const int side = boundaries.outside(position);
        for (const size_t candidate_id : boundaries.all_lines_in_radius(position, 1.1 * width)) {
            const Linef3 &line = boundaries.get_line(candidate_id);
            const Vec2d line_direction = (line.b - line.a).head<2>();
            const double line_length = line_direction.norm();
            if (line_length <= EPSILON)
                continue;
            const double alignment = std::abs(unit_direction.dot(line_direction / line_length));
            Vec3d candidate_position;
            const double candidate_distance =
                std::sqrt(line_alg::distance_to_squared(line, position, &candidate_position));
            const double score = candidate_distance + width * (1.0 - alignment);
            if (score < best_score) {
                best_score = score;
                signed_distance = candidate_distance * side;
                line_id = candidate_id;
                boundary_position = candidate_position;
            }
        }
        return {signed_distance, line_id, boundary_position};
    }

    // Orca: Whether the layer below has an edge under the wall whose contour point is `position` on current line
    // `line_id`: the wall's inward normal must meet the lower contour before leaving the current layer's material,
    // within the metadata cap. Contours run counterclockwise and holes clockwise, so the material is on the left.
    bool has_own_lower_edge(size_t line_id, const Vec3d &position, float width)
    {
        const Vec3d direction = current_boundaries().get_line(line_id).unit_vector();
        const Vec3d inward(-direction.y(), direction.x(), 0.);
        const Linef3 reach(position + inward * (1e-3 * width),
                           position + inward * (0.01 * MAX_OVERHANG_PERCENTAGE * width));
        const auto lower = lower_outline().intersections_with_line<true>(reach);
        if (lower.empty())
            return false;
        const auto current = current_boundaries().intersections_with_line<true>(reach);
        return current.empty() || (current.front().first - reach.a).squaredNorm() >= (lower.front().first - reach.a).squaredNorm();
    }

    // Orca: The share of the bead's cross-section at `position` that has no material below it: of the segment one
    // width long across `path_direction`, the part outside the lower outline. Only the outline's lines within half a
    // width can cross the segment, and the pieces between the crossings alternate sides. One point-in-outline test
    // tells the side of the longest piece at its middle, away from the crossings and from the ends, which often lie on
    // the edges of a lower bead. A line that runs along the segment, up to rounding, crosses it anywhere along it as
    // rounding says, and a corner or an edge along the segment can lie under that middle: the whole segment is then
    // measured again a hair behind along the path, its crossings and its side both. Both lines of a corner on the
    // segment take the same side of it, so the corner moves their crossings only within rounding and matters only under
    // that middle, more than a hair from the segment's ends; past them it crosses nothing on it. An edge along the
    // segment's line that reaches no more than a hair onto the segment cuts off no more than that hair either. So a
    // corner the segment passes through is one crossing, a corner that only touches it two or none, and an edge along
    // more than a hair of it lies ahead of it.
    float unsupported_cross_section_percentage(const Vec3d &position, float width, const Vec2d &path_direction)
    {
        const Boundaries &lower = lower_outline();
        const Vec2d along = path_direction.normalized();
        const Vec2d across(-along.y(), along.x());
        // Also holds the lines that cross the segment moved a hair behind.
        const std::vector<size_t> near_lines = lower.all_lines_in_radius(position, 0.5 * width + EPSILON);
        // A line running along the segment, or ending on it while the middle lies on the outline, up to rounding, sends
        // the whole segment a hair behind. The sides are distances from the segment's line.
        constexpr double on_outline = 1e-9;
        // Off the outline's nanometre grid, so that the segment moved off an edge along it lands on no other.
        constexpr double hair = 1e-7;
        // A line along the segment can cross it only where they overlap, so an overlap within a hair of either end cuts
        // off no more than a hair, and the segment keeps its reading. The band also covers the rounding of the float
        // width, which moves the segment's ends picometres off a lower edge that ends where they should.
        const double end_band = hair / width;
        // The segment's ends and the parameters of its crossings, from 0 to 1.
        std::vector<double> cuts;
        size_t longest = 0;
        Vec3d middle;
        for (double behind = 0.;; behind = hair) {
            const Vec2d start = position.head<2>() - across * (0.5 * width) - along * behind;
            cuts.assign(1, 0.);
            bool along_segment   = false;
            bool ends_on_segment = false;
            for (const size_t line_id : near_lines) {
                const Linef3 &line = lower.get_line(line_id);
                const double side_a = cross2(across, Vec2d(line.a.head<2>() - start));
                const double side_b = cross2(across, Vec2d(line.b.head<2>() - start));
                const bool a_on_line = std::abs(side_a) < on_outline;
                const bool b_on_line = std::abs(side_b) < on_outline;
                if (a_on_line || b_on_line) {
                    // Where the ends on the line lie along the segment, from 0 to 1: one end counts where it lies on
                    // the segment, a line along the segment where it overlaps it, in both cases beyond the band at the
                    // segment's ends.
                    const double t_a        = (line.a.head<2>() - start).dot(across) / width;
                    const double t_b        = (line.b.head<2>() - start).dot(across) / width;
                    const double first      = a_on_line ? t_a : t_b;
                    const double last       = b_on_line ? t_b : t_a;
                    const bool   on_segment = std::max(first, last) > end_band && std::min(first, last) < 1. - end_band;
                    if (a_on_line && b_on_line)
                        along_segment |= on_segment;
                    else
                        ends_on_segment |= on_segment;
                }
                if ((side_a > 0.) == (side_b > 0.))
                    continue;
                const Vec2d crossing = line.a.head<2>() + (line.b - line.a).head<2>() * (side_a / (side_a - side_b));
                const double t = (crossing - start).dot(across) / width;
                if (t > 0. && t < 1.)
                    cuts.push_back(t);
            }
            cuts.push_back(1.);
            std::sort(cuts.begin(), cuts.end());
            longest = 0;
            for (size_t i = 1; i + 1 < cuts.size(); ++i)
                if (cuts[i + 1] - cuts[i] > cuts[longest + 1] - cuts[longest])
                    longest = i;
            const Vec2d point = start + across * (0.5 * (cuts[longest] + cuts[longest + 1]) * width);
            middle = Vec3d(point.x(), point.y(), 0.);
            // The crossings and the middle lie on the line measured, so its sides agree. Only a line along the segment
            // can leave a crossing to rounding, and only it or an end on the segment can put the middle on the outline.
            // A hair behind, the segment is taken as it is: off the nanometre grid, an end lies on it only by chance,
            // as on any section off the axes.
            const auto middle_on_outline = [&]() {
                return std::any_of(near_lines.begin(), near_lines.end(), [&](size_t id) {
                    return line_alg::distance_to_squared(lower.get_line(id), middle) < on_outline * on_outline;
                });
            };
            if (behind > 0. || !(along_segment || (ends_on_segment && middle_on_outline())))
                break;
        }
        const bool longest_unsupported = lower.outside(middle) > 0;
        double unsupported_share = 0.;
        for (size_t i = 0; i + 1 < cuts.size(); ++i)
            if (((i + longest) % 2 == 0) == longest_unsupported)
                unsupported_share += cuts[i + 1] - cuts[i];
        return float(100. * unsupported_share);
    }

    // Orca: Measure displacement from the current contour instead of assuming every path center is
    // exactly half a width inside it. Arachne width and placement changes otherwise make identical
    // consecutive contours look unsupported; fitted arcs need the same correction for their curves.
    // A wall reports how far its bead's outer edge reaches past the lower contour, up to the metadata cap: for the
    // external wall that is the contour offset, which the angle preview converts. Bridges and infill are measured up
    // to a full bead, which already means bridging.
    float overhang_percentage_at(Vec3d position, float width, const Vec2d &path_direction,
                                 bool associate_current_contour)
    {
        constexpr double max_widths = 0.01 * MAX_OVERHANG_PERCENTAGE;
        // Slice boundaries lie in XY. Z-contoured paths carry an extrusion-height offset which
        // must not become part of the horizontal unsupported-width measurement.
        position.z() = 0.0;
        // Orca: Bridges may run through a current-layer solid region whose outer contour says nothing
        // about support below the bridge. They and infill read the unsupported part of their own cross-section, which
        // the material below can leave on both sides.
        if (!associate_current_contour && path_direction.squaredNorm() > 0.)
            return unsupported_cross_section_percentage(position, width, path_direction);
        const auto [previous_distance, previous_line_id, previous_position] =
            lower_outline().distance_from_lines_extra<true>(position);
        // A move with no direction has no cross-section: the nearest lower edge alone gives its unsupported part.
        if (!associate_current_contour)
            return float(100.0 * std::clamp((previous_distance + 0.5 * width) / width, 0.0, 1.0));
        const BoundaryProjection current = boundary_projection_at(
            current_boundaries(), position, width, path_direction);
        constexpr size_t no_line = size_t(-1);
        // Orca: An opposite-facing lower boundary belongs to the other side of a thin wall or a
        // nearby hole, not the current wall's support contour. Its unsupported area must survive
        // even if the current outer boundary itself is unchanged between layers.
        if (current.line_id != no_line && previous_line_id != no_line) {
            const Linef3 &current_line = current_boundaries().get_line(current.line_id);
            const Linef3 &previous_line = lower_outline().get_line(previous_line_id);
            if ((current_line.b - current_line.a).dot(previous_line.b - previous_line.a) < 0.0) {
                // Orca: Retain placement correction against the nearest current boundary so an
                // identical thin contour still reads zero, but do not cap by outer-wall displacement.
                const double current_distance = current_boundaries().distance_from_lines<true>(position);
                const double inset_error = std::isfinite(current_distance) ?
                    std::max(0.0, current_distance + 0.5 * width) : 0.0;
                // From a full bead on, the distance to the far side of a hole or thin wall is no slope of this wall.
                const double widths = (previous_distance + 0.5 * width - inset_error) / width;
                return widths >= 1.0 ? MAX_OVERHANG_PERCENTAGE : float(100.0 * std::max(0.0, widths));
            }
        }
        // Orca: Correct only a path center closer than half a width to its own contour. Deeper inner
        // walls need no correction, and a missing current contour retains the conservative estimate.
        const double current_inset_error = std::isfinite(current.signed_distance) ?
            std::max(0.0, current.signed_distance + 0.5 * width) : 0.0;
        double unsupported_width = previous_distance + 0.5 * width - current_inset_error;
        // Orca: Near an outer contour, cap the unsupported width by the displacement of the associated
        // current boundary point. This rejects a perpendicular neighboring edge as the lower layer's
        // nearest support at a corner. Deeper paths, including bridge interiors, keep the area-based
        // distance because their support cannot be inferred from the outer contour displacement.
        if (current.line_id != no_line && std::isfinite(current.signed_distance) &&
            current.signed_distance >= -0.55 * width) {
            const BoundaryProjection previous = boundary_projection_at(
                lower_outline(), current.position, width, path_direction);
            if (std::isfinite(previous.signed_distance))
                unsupported_width = std::min(unsupported_width, std::max(0.0, previous.signed_distance));
            // Orca: A fully unsupported wall slopes only from a lower edge of its own. Without one, as at the side of
            // a shelf or on an island across a gap from the body, it reads horizontal.
            if (unsupported_width >= width && !has_own_lower_edge(current.line_id, current.position, width))
                return MAX_OVERHANG_PERCENTAGE;
        }
        return float(100.0 * std::clamp(unsupported_width / width, 0.0, max_widths));
    }

public:
    void set_current_object(const PrintObject *object) { current_object = object; }

    // Takes the data computed ahead for the layer about to be generated, replacing the previous layer's.
    void set_precomputed_layers(std::vector<PrecomputedOverhangLayer> &&layers) { precomputed_layers = std::move(layers); }

    // Measures the layer against the layer below it. Not against the layer prepared before it: process_layer() skips
    // layers that need no overhang detection, e.g. where a height range modifier turns overhang speed off.
    void prepare_for_new_layer(const PrintObject * obj, const Layer *layer)
    {
        if (layer == nullptr) return;
        const PrintObject *object = obj;
        const Layer *prev = layer->lower_layer;
        last_prepared_layers[object] = layer;
        next_layer_boundaries[object].reset();
        prev_layer_sources[object] = prev;
        const PrecomputedOverhangLayer *precomputed = precomputed_for(object);
        if (prev == nullptr) {
            prev_layer_boundaries[object]  = nullptr;
            prev_curled_extrusions[object] = nullptr;
        } else if (precomputed != nullptr && precomputed->layer == layer) {
            prev_layer_boundaries[object]  = precomputed->lower_boundaries;
            prev_curled_extrusions[object] = precomputed->lower_curled_lines;
        } else {
            prev_layer_boundaries[object]  = std::make_shared<const Boundaries>(to_unscaled_linesf3(prev->lslices));
            prev_curled_extrusions[object] = std::make_shared<const CurledLines>(prev->curled_lines);
        }
    }

    // Orca: Overhang metadata measures a wall against the layer directly below it like prepare_for_new_layer(), but for
    // every layer and without the curled-edge trees. `lower_boundaries` and `boundaries` may hand over the outlines of
    // that layer and of `layer` computed ahead.
    void prepare_for_lower_layer(const PrintObject *object, const Layer *layer,
                                 std::shared_ptr<const Boundaries> lower_boundaries = nullptr,
                                 std::shared_ptr<const Boundaries> boundaries = nullptr)
    {
        if (layer == nullptr) return;
        last_prepared_layers[object] = layer;
        next_layer_boundaries[object] = std::move(boundaries);
        prev_layer_sources[object] = layer->lower_layer;
        prev_layer_boundaries[object] = layer->lower_layer == nullptr ? nullptr : std::move(lower_boundaries);
    }

    // The data the generator computed ahead for `layer` of `object`, if any.
    const PrecomputedOverhangLayer *precomputed_layer(const PrintObject *object, const Layer *layer) const
    {
        const PrecomputedOverhangLayer *precomputed = precomputed_for(object);
        return precomputed != nullptr && precomputed->layer == layer ? precomputed : nullptr;
    }

    // Preview-only material reference, kept apart from the speed/fan contour trees: measures the infill of `object`
    // against the printed footprint of `support_layer`. Each footprint is built once until forget_infill_footprints().
    void prepare_for_infill_layer(const PrintObject *object, const Layer *support_layer,
                                  std::shared_ptr<const Boundaries> footprint = nullptr)
    {
        std::shared_ptr<const Boundaries> &cached = infill_footprints[support_layer];
        if (footprint)
            cached = std::move(footprint);
        else if (!cached)
            cached = infill_support_footprint(support_layer);
        prev_layer_boundaries[object] = cached;
        // A footprint, not a layer's outline. The tree is always set here; without a source, lower_outline() could
        // never replace it by the layer's outline if it were reset.
        prev_layer_sources[object] = nullptr;
    }

    // Measures the current object's infill against `support_layer`, as prepare_for_infill_layer() does.
    void select_infill_support(const Layer *support_layer) { prepare_for_infill_layer(current_object, support_layer); }

    // Drops the footprints of the previous printed layer.
    void forget_infill_footprints() { infill_footprints.clear(); }

    // Sample equal-length cells independently instead of attributing their maximum to the whole G1.
    // These percentages describe preview spans; the original extrusion remains one printer move.
    std::vector<float> estimate_overhang_line_percentages(const Vec3d &start, const Vec3d &end, float width,
                                                          size_t intervals, bool associate_current_contour = false)
    {
        if (width <= EPSILON || intervals == 0)
            return {};
        std::vector<float> percentages(intervals);
        const Vec2d direction = (end - start).head<2>();
        for (size_t i = 0; i < intervals; ++i)
            percentages[i] = overhang_percentage_at(start + (end - start) * ((double(i) + 0.5) / intervals),
                width, direction, associate_current_contour);
        return percentages;
    }

    // Orca: Sample the fitted circle itself, not its source chords. Samples include both endpoints
    // and are uniformly spaced in arc progress, so they can be mapped onto any preview tessellation.
    // The caller bounds the interval count; sampling must never modify the fitted printer move.
    std::vector<float> estimate_overhang_arc_percentages(const ArcSegment &arc, float width, size_t intervals,
                                                         bool associate_current_contour = true)
    {
        if (!arc.is_valid() || width <= EPSILON || intervals == 0)
            return {};
        std::vector<float> percentages(intervals + 1);
        const Vec2d center = unscaled(arc.center);
        const double radius = arc.radius * SCALING_FACTOR;
        // The salvage branch of ArcSegment::try_create_arc flips the direction and corrects the length but keeps
        // angle_radians of the rejected direction, so take the sweep of the emitted G2/G3 from those two.
        const double sweep = (arc.direction == ArcDirection::Arc_Dir_CW ? -1.0 : 1.0) * arc.length / arc.radius;
        // The direction of travel, which an infill sample on an edge of the material below looks behind along.
        const double turn = sweep < 0. ? -1. : 1.;
        // Orca: The shared current-contour baseline also cancels the apparent protrusion caused by
        // replacing the current layer's polygonal chords with the fitted curve.
        for (size_t i = 0; i <= intervals; ++i) {
            const double angle = arc.polar_start_theta + sweep * (double(i) / intervals);
            const Vec3d position(center.x() + radius * std::cos(angle), center.y() + radius * std::sin(angle), 0.0);
            const Vec2d tangent = turn * Vec2d(-std::sin(angle), std::cos(angle));
            percentages[i] = overhang_percentage_at(position, width, tangent, associate_current_contour);
        }
        return percentages;
    }

    std::vector<ProcessedPoint> estimate_extrusion_quality(const ExtrusionPath                &path,
                                                           const ConfigOptionPercents         &overlaps,
                                                           const ConfigOptionFloatsOrPercents &speeds,
                                                           float                               ext_perimeter_speed,
                                                           float                               original_speed,
                                                           bool                                slowdown_for_curled_edges,
                                                           // Overlap at or below which the overhang fan switches on; negative when the fan
                                                           // does not depend on overlap.
                                                           float                               fan_overlap_threshold = -1.0f,
                                                           // Limit of overhang speed-ups in mm/s, the volumetric limit; zero disables speed-ups,
                                                           // so no point is printed faster than the path speed. Only outer and inner walls
                                                           // are sped up.
                                                           float                               max_speed = 0.f,
                                                           // Overhang in mm that a supported wall may read because
                                                           // contours are simplified. Speeds that start at 0% start
                                                           // beyond it instead, except for curled edges.
                                                           float                               contour_error = 0.f)
    {
        size_t                               speed_sections_count = std::min(overlaps.values.size(), speeds.values.size());
        std::vector<std::pair<float, float>> speed_sections;
        
        
        
        for (size_t i = 0; i < speed_sections_count; i++) {
            float distance = path.width * (1.0 - (overlaps.get_at(i) / 100.0));
            float speed    = speeds.get_at(i).percent ? (ext_perimeter_speed * speeds.get_at(i).value / 100.0) : speeds.get_at(i).value;
            speed_sections.push_back({distance, speed});
        }
        std::sort(speed_sections.begin(), speed_sections.end(),
                  [](const std::pair<float, float> &a, const std::pair<float, float> &b) { 
                    if (a.first == b.first) {
                        return a.second > b.second;
                    }
                    return a.first < b.first; });

        std::pair<float, float> last_section{INFINITY, 0};
        for (auto &section : speed_sections) {
            if (section.first == last_section.first) {
                section.second = last_section.second;
            } else {
                last_section = section;
            }
        }

        // Bridges and overhang walls keep their own speed.
        if (max_speed <= 0.f || (path.role() != erExternalPerimeter && path.role() != erPerimeter))
            max_speed = original_speed;
        const auto is_speedup = [&](size_t i) {
            // The last point, at 100%, is the bridge speed or, with the slowdown for curled perimeters, the 87% target.
            // It is never a speed-up, so a fully unsupported wall keeps its path speed.
            return max_speed > original_speed && speed_sections[i].second > ext_perimeter_speed && i + 1 < speed_sections.size();
        };
        bool has_speedup = false;
        for (size_t i = 0; i < speed_sections.size() && !has_speedup; ++i)
            has_speedup = is_speedup(i);
        
        // Keep the legacy slowdown threshold unless the contour error lies beyond it; speed-up ramps start at the
        // preceding control point.
        const bool starts_at_supported_boundary = speed_sections.front().first <= EPSILON;
        const float supported_distance_tolerance = starts_at_supported_boundary ? path.width * 0.001f : 0.f;
        // An overhang read against simplified contours starts its first ramp beyond their error, or a supported wall
        // would change speed along its length. The ramp starts no later than its own end, so a coarse resolution leaves
        // the speeds from there on alone. An error within the legacy threshold, and curled edges, which are predicted
        // and not read, leave the ramp as before.
        const float contour_ramp_start =
            starts_at_supported_boundary && speed_sections.size() > 1 && contour_error > supported_distance_tolerance ?
            std::min(contour_error, speed_sections[1].first) : speed_sections.front().first;
        float speed_change_distance = -1.f;
        for (size_t i = starts_at_supported_boundary ? 1 : 0; i < speed_sections.size(); ++i) {
            const auto &section = speed_sections[i];
            const bool speedup = is_speedup(i) && section.second > original_speed + 1.f;
            if (section.second > original_speed && !speedup)
                continue;
            const bool interpolate = i > 0 && (speedup || (starts_at_supported_boundary && section.second < original_speed - 1.f));
            speed_change_distance = interpolate ?
                std::max(i == 1 ? contour_ramp_start : speed_sections[i - 1].first, supported_distance_tolerance) :
                section.first;
            break;
        }

        // A reading keeps the original speed short of the start of the first ramp, and up to the first point plus,
        // with a speed set at 0%, the legacy threshold. A ramp that the contour error leaves out reaches its target at
        // its end.
        auto speed_at = [&](float distance, float ramp_start) {
            float final_speed;
            float speed_limit = original_speed;
            if (distance < ramp_start || distance <= speed_sections.front().first + supported_distance_tolerance) {
                final_speed = original_speed;
            } else if (distance >= speed_sections.back().first) {
                final_speed = speed_sections.back().second;
                if (is_speedup(speed_sections.size() - 1))
                    speed_limit = max_speed;
            } else {
                size_t section_idx = 0;
                while (distance > speed_sections[section_idx + 1].first) {
                    section_idx++;
                }
                const float from_distance = section_idx == 0 ? ramp_start : speed_sections[section_idx].first;
                const float span          = speed_sections[section_idx + 1].first - from_distance;
                float t = span > 0.f ? (distance - from_distance) / span : 1.f;
                t           = std::clamp(t, 0.0f, 1.0f);
                float from_speed = speed_sections[section_idx].second;
                float to_speed = speed_sections[section_idx + 1].second;
                const bool from_speedup = is_speedup(section_idx);
                const bool to_speedup = is_speedup(section_idx + 1);
                if (from_speedup || to_speedup) {
                    // Only the adjacent speed-up ramp uses adjusted endpoints. Elsewhere keep the
                    // legacy clamp AFTER interpolation, including on small or slowed-down perimeters.
                    if (!from_speedup)
                        from_speed = std::min(from_speed, original_speed);
                    if (!to_speedup)
                        to_speed = std::min(to_speed, original_speed);
                    speed_limit = max_speed;
                }
                final_speed = (1.0f - t) * from_speed + t * to_speed;
            }
            // The volumetric limit caps speed-ups only: a path speed above it, such as a resonance-avoidance boost, is
            // left to the settings that chose it.
            return std::min(std::round(final_speed), speed_limit);
        };
        auto calculate_speed = [&](float distance) { return speed_at(distance, contour_ramp_start); };

        // Precomputed distances hold only if they were measured against the layer prev_layer_boundaries is built from.
        const std::unordered_map<Point3, double, Point3Hash> *known = nullptr;
        if (const PrecomputedOverhangLayer *precomputed = precomputed_for(current_object);
            precomputed != nullptr && precomputed->layer->lower_layer == prev_layer_sources[current_object])
            known = &precomputed->distances;
        const Boundaries  &prev_boundaries = lower_outline();
        const CurledLines &prev_curled     = or_empty(prev_curled_extrusions[current_object]);
        auto known_distance = [known](const Point3 &point) -> const double * {
            if (known == nullptr)
                return nullptr;
            auto it = known->find(point);
            return it == known->end() ? nullptr : &it->second;
        };

        // Compare actual feedrates after path and volumetric limits; the fan threshold
        // independently retains cooling transitions. Reuse cached input distances.
        std::vector<ExtendedPoint<3>> extended_points =
            estimate_points_properties<true, true, true, true, false>(path.polyline.points, prev_boundaries, path.width, -1,
                                                               speed_change_distance, calculate_speed, fan_overlap_threshold,
                                                               known_distance, has_speedup);
        const auto width_inv = 1.0f / path.width;
        std::vector<ProcessedPoint> processed_points;
        processed_points.reserve(extended_points.size());
        for (size_t i = 0; i < extended_points.size(); i++) {
            const ExtendedPoint<3>& curr = extended_points[i];
            const ExtendedPoint<3>& next = extended_points[i + 1 < extended_points.size() ? i + 1 : i];

            float artificial_distance_to_curled_lines = 0.0;
            if(slowdown_for_curled_edges) {
            	// The following code artifically increases the distance to provide slowdown for extrusions that are over curled lines
            	const double dist_limit = 10.0 * path.width;
				{
                    Vec3d middle       = 0.5 * (curr.position + next.position);
                    auto  line_indices = prev_curled.all_lines_in_radius(Point::new_scale(middle),
                                                                                                    scale_(dist_limit));
                    if (!line_indices.empty()) {
                        double len = (next.position - curr.position).norm();
                        // For long lines, there is a problem with the additional slowdown. If by accident, there is small curled line near the middle of this long line
                    	//  The whole segment gets slower unnecesarily. For these long lines, we do additional check whether it is worth slowing down.
                    	// NOTE that this is still quite rough approximation, e.g. we are still checking lines only near the middle point
                    	// TODO maybe split the lines into smaller segments before running this alg? but can be demanding, and GCode will be huge
                    	if (len > 2) {
                            Vec2d dir   = Vec2d(next.position.head<2>() - curr.position.head<2>()) / len;
                            Vec2d right = Vec2d(-dir.y(), dir.x());

                            Polygon box_of_influence = {
                                scaled(Vec2d(curr.position.head<2>() + right * dist_limit)),
                                scaled(Vec2d(next.position.head<2>() + right * dist_limit)),
                                scaled(Vec2d(next.position.head<2>() - right * dist_limit)),
                                scaled(Vec2d(curr.position.head<2>() - right * dist_limit)),
                            };

                            double projected_lengths_sum = 0;
                            for (size_t idx : line_indices) {
                                const CurledLine& line   = prev_curled.get_line(idx);
                                Lines             inside = intersection_ln({{line.a, line.b}}, {box_of_influence});
                            	if (inside.empty())
                                	continue;
                            	double projected_length = abs(dir.dot(unscaled(Vec2d((inside.back().b - inside.back().a).cast<double>()))));
                            	projected_lengths_sum += projected_length;
                            }
                            if (projected_lengths_sum < 0.4 * len) {
                                line_indices.clear();
                            }
                        }
                    
                    	for (size_t idx : line_indices) {
                        	const CurledLine &line                 = prev_curled.get_line(idx);
                        	float             distance_from_curled = unscaled(line_alg::distance_to(line, Point::new_scale(middle)));
                        	float             dist                 = path.width * (1.0 - (distance_from_curled / dist_limit)) *
                                     (1.0 - (distance_from_curled / dist_limit)) *
                                     (line.curled_height / (path.height * 10.0f)); // max_curled_height_factor from SupportSpotGenerator
                        	artificial_distance_to_curled_lines = std::max(artificial_distance_to_curled_lines, dist);
                    	}
                    }
                }
            }	

            float extrusion_speed = std::min(calculate_speed(curr.distance), calculate_speed(next.distance));
            
            if (slowdown_for_curled_edges && (artificial_distance_to_curled_lines > 0.0f || !has_speedup)) {
                // Only a detected curl may cancel a speed-up; its own reading must never accelerate the path. Without
                // speed-ups the reading always applies, which rounds the speed down to the whole path speed as before.
                const float curled_ramp_start = speed_sections.front().first;
                float curled_speed =
                    std::min(speed_at(artificial_distance_to_curled_lines, curled_ramp_start), original_speed);
            	extrusion_speed       = std::min(curled_speed, extrusion_speed); // adjust extrusion speed based on what is smallest - the calculated overhang speed or the artificial curled speed
            }
            
            float overlap = std::min(1 - (curr.distance+artificial_distance_to_curled_lines) * width_inv, 1 - (next.distance+artificial_distance_to_curled_lines) * width_inv);

            processed_points.push_back({Point3(scaled(curr.position)), extrusion_speed, overlap});
        }
        return processed_points;
    }
};

} // namespace Slic3r

#endif // slic3r_ExtrusionProcessor_hpp_
