#include "OverhangWallOverlap.hpp"

#include "../AABBTreeLines.hpp"
#include "../Line.hpp"
#include "../Point.hpp"
#include "../Polyline.hpp"
#include "../libslic3r.h"
#include "utils/ExtrusionJunction.hpp"
#include "utils/ExtrusionLine.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <limits>
#include <tuple>
#include <utility>
#include <vector>

namespace Slic3r::Arachne {
namespace {

struct WallSupportSample {
    double distance;
    double unsupported;
};

struct WallOverlapPoint {
    double distance;
    double overlap;
};

using WallSupport = std::vector<WallSupportSample>;
using WallOverlapProfile = std::vector<WallOverlapPoint>;
using WallDistancer = AABBTreeLines::LinesDistancer<ThickLine>;

struct WallOverlapRegion {
    double begin, end;
    size_t first_target, last_target;
    WallOverlapPoint entry, exit;
};

// Support and overlap are separate scalar fields on the original wall's arc length.
template<class Sample>
double profile_value(const std::vector<Sample> &profile, double distance, double Sample::*value)
{
    auto right = std::upper_bound(profile.begin(), profile.end(), distance,
                                 [](double s, const Sample &point) { return s < point.distance; });
    if (right == profile.begin())
        return (*right).*value;
    if (right == profile.end())
        return profile.back().*value;
    const Sample &left = *(right - 1);
    const double t = (distance - left.distance) / (right->distance - left.distance);
    return left.*value + t * ((*right).*value - left.*value);
}

double overlap_factor(double unsupported, double start, double full)
{
    return full > start ? std::clamp((unsupported - start) / (full - start), 0., 1.) : double(unsupported > start);
}

WallSupport insert_support_thresholds(const WallSupport &support, double start, double full)
{
    // A full threshold at or below start adds no crossing of its own.
    std::array<double, 3> thresholds{0., start, std::max(start, full)};
    const size_t count = std::unique(thresholds.begin(), thresholds.end()) - thresholds.begin();
    WallSupport samples;
    samples.reserve(support.size());
    samples.push_back(support.front());
    for (size_t i = 1; i < support.size(); ++i) {
        const WallSupportSample &a = support[i - 1];
        const WallSupportSample &b = support[i];
        // Append crossings in path order, without a temporary array for each segment.
        for (size_t j = 0; j < count; ++j) {
            const double threshold = thresholds[b.unsupported > a.unsupported ? j : count - 1 - j];
            if ((a.unsupported < threshold && threshold < b.unsupported) ||
                (b.unsupported < threshold && threshold < a.unsupported)) {
                const double t = (threshold - a.unsupported) / (b.unsupported - a.unsupported);
                samples.push_back({a.distance + t * (b.distance - a.distance), threshold});
            }
        }
        samples.push_back(b);
    }
    return samples;
}

std::vector<WallOverlapRegion> find_overlap_regions(const WallSupport &samples, double start, double full, double max_length)
{
    std::vector<double> zero_positions;
    for (const WallSupportSample &sample : samples)
        if (sample.unsupported <= 0.)
            zero_positions.push_back(sample.distance);

    std::vector<WallOverlapRegion> regions;
    for (size_t i = 0; i < samples.size();) {
        if (samples[i].unsupported <= start) {
            ++i;
            continue;
        }
        const size_t first = i;
        double peak = samples[i].unsupported;
        while (i + 1 < samples.size() && samples[i + 1].unsupported > start)
            peak = std::max(peak, samples[++i].unsupported);
        const size_t last = i++;
        const size_t begin = first > 0 ? first - 1 : first;
        const size_t end = last + 1 < samples.size() ? last + 1 : last;
        double entry = std::max(samples.front().distance, samples[begin].distance - max_length);
        double exit = std::min(samples.back().distance, samples[end].distance + max_length);
        const auto previous_zero = std::upper_bound(zero_positions.begin(), zero_positions.end(), samples[begin].distance);
        if (previous_zero != zero_positions.begin())
            entry = std::max(entry, *(previous_zero - 1));
        const auto next_zero = std::lower_bound(zero_positions.begin(), zero_positions.end(), samples[end].distance);
        if (next_zero != zero_positions.end())
            exit = std::min(exit, *next_zero);

        // Without room to extend, the crossing anchors the ramp at zero.
        // This includes zero thresholds and crossings at natural endpoints.
        const double target = std::min(full, peak);
        size_t first_target = entry < samples[begin].distance ? begin : first;
        size_t last_target  = exit > samples[end].distance ? end : last;
        // Open endpoints already above the trigger keep their local factor.
        while (first > 0 && first_target < last && samples[first_target].unsupported < target)
            ++first_target;
        while (last + 1 < samples.size() && last_target > first && samples[last_target].unsupported < target)
            --last_target;
        regions.push_back({samples[begin].distance, samples[end].distance, first_target, last_target, {entry, 0.}, {exit, 0.}});
    }
    return regions;
}

double minimum_support_position(const WallSupport &samples, double begin, double end)
{
    WallSupport candidates{{begin, std::max(0., profile_value(samples, begin, &WallSupportSample::unsupported))}};
    auto it = std::upper_bound(samples.begin(), samples.end(), begin,
                               [](double s, const WallSupportSample &sample) { return s < sample.distance; });
    for (; it != samples.end() && it->distance < end; ++it)
        candidates.push_back({it->distance, std::max(0., it->unsupported)});
    candidates.push_back({end, std::max(0., profile_value(samples, end, &WallSupportSample::unsupported))});
    const double minimum = std::min_element(candidates.begin(), candidates.end(),
        [](const WallSupportSample &a, const WallSupportSample &b) { return a.unsupported < b.unsupported; })->unsupported;
    const double middle = 0.5 * (begin + end);
    double handoff = begin, best_distance = std::numeric_limits<double>::max();
    // For disjoint equal minima, choose the minimum plateau closest to the middle.
    constexpr double support_tolerance = 1e-9;
    for (size_t i = 0; i < candidates.size(); ++i) {
        if (std::abs(candidates[i].unsupported - minimum) > support_tolerance)
            continue;
        const double plateau_begin = candidates[i].distance;
        while (i + 1 < candidates.size() && std::abs(candidates[i + 1].unsupported - minimum) <= support_tolerance)
            ++i;
        const double midpoint = 0.5 * (plateau_begin + candidates[i].distance);
        if (std::abs(midpoint - middle) < best_distance) {
            handoff = midpoint;
            best_distance = std::abs(midpoint - middle);
        }
    }
    return handoff;
}

void merge_overlap_transitions(std::vector<WallOverlapRegion> &regions, const WallSupport &samples, double start, double full)
{
    for (size_t i = 1; i < regions.size(); ++i) {
        WallOverlapRegion &left = regions[i - 1];
        WallOverlapRegion &right = regions[i];
        const double begin = std::max(left.end, right.entry.distance);
        const double end = std::min(right.begin, left.exit.distance);
        if (begin > end)
            continue;

        const double handoff = minimum_support_position(samples, begin, end);
        const WallSupportSample &left_target = samples[left.last_target];
        const WallSupportSample &right_target = samples[right.first_target];
        const double left_height = full <= start ? 1. : overlap_factor(left_target.unsupported, start, full);
        const double right_height = full <= start ? 1. : overlap_factor(right_target.unsupported, start, full);
        const double left_value = left.exit.distance > left_target.distance ?
            left_height * ((left.exit.distance - handoff) / (left.exit.distance - left_target.distance)) : left_height;
        const double right_value = right_target.distance > right.entry.distance ?
            right_height * ((handoff - right.entry.distance) / (right_target.distance - right.entry.distance)) : right_height;
        left.exit = right.entry = {handoff, 0.5 * (left_value + right_value)};
    }
}

WallOverlapProfile make_overlap_profile(const WallSupport &support, double start, double full, double max_length)
{
    const WallSupport samples = insert_support_thresholds(support, start, full);
    std::vector<WallOverlapRegion> regions = find_overlap_regions(samples, start, full, max_length);
    merge_overlap_transitions(regions, samples, start, full);

    WallOverlapProfile profile;
    auto append = [&profile](WallOverlapPoint point) {
        if (!profile.empty() && point.distance == profile.back().distance)
            profile.back() = point;
        else
            profile.push_back(point);
    };
    append({samples.front().distance, overlap_factor(samples.front().unsupported, start, full)});
    for (const WallOverlapRegion &region : regions) {
        if (region.entry.distance < samples[region.first_target].distance)
            append(region.entry);
        for (size_t i = region.first_target; i <= region.last_target; ++i)
            append({samples[i].distance, full <= start ? 1. : overlap_factor(samples[i].unsupported, start, full)});
        if (region.exit.distance > samples[region.last_target].distance)
            append(region.exit);
    }
    append({samples.back().distance, overlap_factor(samples.back().unsupported, start, full)});
    return profile;
}

WallOverlapProfile wall_overlap_profile(const WallSupport &support, bool closed, double start, double full, double max_length)
{
    // A loop above the trigger everywhere has no entry or exit to extend
    // across the seam, but it can still cross the full threshold.
    if (!closed || std::all_of(support.begin(), support.end(), [start](const WallSupportSample &sample) {
            return sample.unsupported > start;
        }))
        return make_overlap_profile(support, start, full, max_length);

    // Three periods let the same linear algorithm handle the seam. Keep the middle one.
    const double length = support.back().distance;
    WallSupport periodic;
    periodic.reserve(3 * support.size());
    for (size_t period = 0; period < 3; ++period)
        for (size_t i = 0; i + 1 < support.size(); ++i)
            periodic.push_back({support[i].distance + period * length, support[i].unsupported});
    periodic.push_back({3 * length, support.front().unsupported});
    const WallOverlapProfile expanded = make_overlap_profile(periodic, start, full, std::min(max_length, length));
    WallOverlapProfile profile{{0., profile_value(expanded, length, &WallOverlapPoint::overlap)}};
    for (const WallOverlapPoint &point : expanded)
        if (point.distance > length && point.distance < 2 * length)
            profile.push_back({point.distance - length, point.overlap});
    profile.push_back({length, profile.front().overlap});
    return profile;
}

ExtrusionJunction interpolate_junction(const ExtrusionJunction &a, const ExtrusionJunction &b, double t)
{
    return {Point(Vec2d(a.p.cast<double>() + t * (b.p - a.p).cast<double>())),
            coord_t(std::lround(a.w + t * (b.w - a.w))), coord_t(a.perimeter_index)};
}

ExtrusionJunctions sample_overlap_wall(const ExtrusionJunctions &junctions)
{
    if (junctions.size() < 2)
        return junctions;
    ExtrusionJunctions sampled;
    sampled.reserve(junctions.size());
    for (size_t i = 1; i < junctions.size(); ++i) {
        const ExtrusionJunction &a = junctions[i - 1];
        const ExtrusionJunction &b = junctions[i];
        sampled.push_back(a);
        const size_t segments = size_t(std::ceil((b.p - a.p).cast<double>().norm() / scale_(0.2)));
        for (size_t j = 1; j < segments; ++j) {
            const double t = double(j) / segments;
            sampled.push_back(interpolate_junction(a, b, t));
        }
    }
    sampled.push_back(junctions.back());
    return sampled;
}

WallSupport sample_wall_support(const ExtrusionJunctions &junctions, const WallDistancer &outer,
                               const AABBTreeLines::LinesDistancer<Line> &support, double reach)
{
    WallSupport samples;
    samples.reserve(junctions.size());
    double position = 0.;
    for (size_t i = 0; i < junctions.size(); ++i) {
        const Point &point = junctions[i].p;
        if (i > 0)
            position += (point - junctions[i - 1].p).cast<double>().norm();
        const auto [distance, source_idx, nearest] = outer.distance_from_lines_extra<false>(point);
        double unsupported = 0.;
        // Only paired walls within reach contribute support and overlap.
        if (distance > 0 && distance < reach) {
            const ThickLine &source = outer.get_line(source_idx);
            const Vec2d direction = (source.b - source.a).cast<double>();
            const double t = direction.squaredNorm() > 0 ?
                std::clamp((nearest - source.a.cast<double>()).dot(direction) / direction.squaredNorm(), 0., 1.) : 0.;
            const double width = source.a_width + t * (source.b_width - source.a_width);
            if (width > 0) {
                if (support.get_lines().empty()) {
                    unsupported = 1.;
                } else {
                    const double support_distance = support.distance_from_lines<true>(nearest.cast<coord_t>());
                    // Retain negative values until the zero crossings have been interpolated.
                    unsupported = std::min(1., 0.5 + support_distance / width);
                }
            }
        }
        samples.push_back({position, unsupported});
    }
    return samples;
}

// The two sides of a corner each need half the added width in their normal
// direction. Limit the miter at sharp turns, where the two normals oppose.
Vec2d outward_direction(const ExtrusionJunctions &points, size_t i, bool closed, const Vec2d &towards_outer)
{
    const size_t count = points.size() - size_t(closed);
    if (count < 3 || (!closed && (i == 0 || i + 1 == count)))
        return towards_outer;
    size_t prev = (i + count - 1) % count, next = (i + 1) % count;
    // A stitched seam may have two widths at one corner. Both use its miter.
    if (!closed && prev > 0 && points[prev].p == points[i].p)
        --prev;
    if (!closed && next + 1 < count && points[next].p == points[i].p)
        ++next;
    const Vec2d incoming = (points[i].p - points[prev].p).cast<double>().normalized();
    const Vec2d outgoing = (points[next].p - points[i].p).cast<double>().normalized();
    const double dot = incoming.dot(outgoing);
    if (dot <= -0.5 || incoming.isZero() || outgoing.isZero())
        return towards_outer;
    Vec2d normal(-incoming.y() - outgoing.y(), incoming.x() + outgoing.x());
    if (normal.dot(towards_outer) < 0.)
        normal = -normal;
    return normal / (1. + dot);
}

// Index a clipped piece on the full wall, accounting for Clipper reversing it
// or splitting it through the original loop start. Keep all profile breakpoints.
WallOverlapProfile piece_profile(const ExtrusionJunctions &piece, const AABBTreeLines::LinesDistancer<Line> &source,
                                 const WallSupport &support, const WallOverlapProfile &profile, bool closed)
{
    assert(piece.size() >= 2);
    double length = 0., longest = 0., piece_midpoint = 0.;
    size_t longest_end = 1;
    for (size_t i = 1; i < piece.size(); ++i) {
        const double len = (piece[i].p - piece[i - 1].p).cast<double>().norm();
        if (len > longest) {
            longest = len;
            longest_end = i;
            piece_midpoint = length + 0.5 * len;
        }
        length += len;
    }

    // Project just the longest edge's midpoint to avoid ambiguity at corners.
    const Point &a = piece[longest_end - 1].p;
    const Vec2d edge = (piece[longest_end].p - a).cast<double>();
    const auto [distance, idx, nearest] = source.distance_from_lines_extra<false>(Point(Vec2d(a.cast<double>() + 0.5 * edge)));
    const Line &line = source.get_line(idx);
    const bool reversed = edge.dot((line.b - line.a).cast<double>()) < 0.;
    const double source_midpoint = support[idx].distance + (nearest - line.a.cast<double>()).norm();
    double start = reversed ? source_midpoint + piece_midpoint - length : source_midpoint - piece_midpoint;
    const double period = support.back().distance;
    if (closed && start < 0.)
        start += period;
    const double end = start + length;
    WallOverlapProfile local{{0., profile_value(profile, start, &WallOverlapPoint::overlap)}};
    auto copy_range = [&](double shift) {
        auto it = std::upper_bound(profile.begin(), profile.end(), start - shift,
                                   [](double s, const WallOverlapPoint &p) { return s < p.distance; });
        for (; it != profile.end() && it->distance + shift < end; ++it)
            if (it->distance + shift - start > local.back().distance)
                local.push_back({it->distance + shift - start, it->overlap});
    };
    copy_range(0.);
    if (closed && end > period)
        copy_range(period);
    local.push_back({length, profile_value(profile, closed && end > period ? end - period : end, &WallOverlapPoint::overlap)});
    if (reversed) {
        std::reverse(local.begin(), local.end());
        for (auto &point : local)
            point.distance = length - point.distance;
    }
    return local;
}

struct BridgeTaper {
    bool start, end;
    double transition;
};

bool widen_wall(ExtrusionLine &wall, const ExtrusionJunctions &samples, WallOverlapProfile &profile,
                const WallDistancer &outer, double reach, double limit, BridgeTaper taper = {})
{
    const bool closed = wall.is_closed && samples.front().p == samples.back().p;
    const double length = profile.back().distance;
    if (taper.start || taper.end) {
        // Preserve the ramp ends or the shared peak of two short ramps.
        const double ramp = std::min(taper.transition, taper.start && taper.end ? 0.5 * length : length);
        auto insert = [&](double s) {
            auto it = std::lower_bound(profile.begin(), profile.end(), s,
                                       [](const WallOverlapPoint &p, double distance) { return p.distance < distance; });
            if (it != profile.end() && it->distance != s)
                profile.insert(it, {s, profile_value(profile, s, &WallOverlapPoint::overlap)});
        };
        if (taper.start)
            insert(ramp);
        if (taper.end)
            insert(length - ramp);
    }

    auto direction_at = [&](size_t i, const Point &p, bool interpolated) -> Vec2d {
        const auto [distance, index, nearest] = outer.distance_from_lines_extra<false>(p);
        if (!(distance > 0 && distance < reach))
            return Vec2d::Zero();
        const Vec2d towards_outer = nearest - p.cast<double>();
        if (!interpolated)
            return outward_direction(samples, i, closed, towards_outer / distance);
        // A control point inside an edge uses that edge's normal.
        const Vec2d tangent = (samples[i].p - samples[i - 1].p).cast<double>().normalized();
        const Vec2d normal(-tangent.y(), tangent.x());
        return normal.dot(towards_outer) < 0. ? Vec2d(-normal) : normal;
    };

    ExtrusionJunctions adjusted;
    adjusted.reserve(wall.size());
    // Keep original vertices. Extra samples are only needed where the offset
    // or width changes; do not turn long straight walls into 0.2 mm moves.
    Point previous_offset = Point::Zero();
    coord_t previous_delta = 0;
    bool previous_sample = false;
    bool widened = false;
    size_t original_idx = 0;
    auto append_point = [&](size_t i, ExtrusionJunction junction, const WallOverlapPoint &point, bool interpolated) {
        const bool original = !interpolated && original_idx < wall.size() && junction.p == wall.junctions[original_idx].p;
        if (original)
            ++original_idx;
        double factor = point.overlap;
        if (taper.start || taper.end) {
            const double distance = std::min(taper.start ? point.distance : length, taper.end ? length - point.distance : length);
            factor *= std::min(1., distance / taper.transition);
        }
        const coord_t requested = coord_t(std::lround(limit * factor));
        const Vec2d direction = requested > 0 ? direction_at(i, junction.p, interpolated) : Vec2d::Zero();
        const coord_t delta = direction.isZero() ? 0 : requested;
        widened |= delta > 0;
        const Point offset(Vec2d(direction * (0.5 * delta)));
        junction.p += offset;
        junction.w += delta;
        const bool same = delta == previous_delta && offset == previous_offset;
        if (previous_sample && same)
            adjusted.pop_back();
        adjusted.push_back(junction);
        previous_sample = !original && same;
        previous_delta = delta;
        previous_offset = offset;
    };

    size_t control = 0;
    double end = 0.;
    for (size_t i = 0; i < samples.size(); ++i) {
        const ExtrusionJunction &b = samples[i];
        const double begin = end;
        if (i > 0)
            end += (b.p - samples[i - 1].p).cast<double>().norm();
        // Insert exact threshold crossings and ramp handoffs between support samples.
        while (control < profile.size() && profile[control].distance < end) {
            const WallOverlapPoint &point = profile[control++];
            if (point.distance <= begin + SCALED_EPSILON || point.distance >= end - SCALED_EPSILON)
                continue;
            const double t = (point.distance - begin) / (end - begin);
            append_point(i, interpolate_junction(samples[i - 1], b, t), point, true);
        }
        const double position = i + 1 == samples.size() ? length : end;
        append_point(i, b, {position, profile_value(profile, position, &WallOverlapPoint::overlap)}, false);
    }
    if (!widened)
        return false;
    // Arachne may retain distinct incoming and outgoing widths at the seam.
    if (closed)
        adjusted.back().p = adjusted.front().p;
    wall.junctions.swap(adjusted);
    return true;
}

// Clipper may split a span at the arbitrary start of a loop.
void join_at_seam(VariableWidthLines &pieces, const Point &seam)
{
    ExtrusionLine *first = nullptr;
    for (auto it = pieces.begin(); it != pieces.end(); ++it) {
        if (it->size() < 2)
            continue;
        if (it->front().p != seam && it->back().p != seam)
            continue;
        if (!first) {
            first = &*it;
            continue;
        }
        if (first->front().p == seam)
            first->reverse();
        if (it->back().p == seam)
            it->reverse();
        // Keep both widths at a discontinuity. VariableWidth skips the zero-length edge.
        const bool shared_width = first->back().w == it->front().w;
        first->junctions.insert(first->end(), it->begin() + (shared_width ? 1 : 0), it->end());
        pieces.erase(it);
        break;
    }
}

} // namespace

OverhangWallOverlap::OverhangWallOverlap(const std::vector<VariableWidthLines> &walls, const AABBTreeLines::LinesDistancer<Line> &support,
                                         const Params &params)
    : m_params(params), m_support(support)
{
    // Both the support measurement and the direction refer to the original
    // neighbor, even when that neighbor has already been widened for output.
    // Arachne orders the groups from outside in and may omit empty insets.
    // Only index an outer group when the next inset actually uses it.
    const VariableWidthLines *previous = nullptr;
    for (const VariableWidthLines &group : walls) {
        if (group.empty())
            continue;
        const auto *outer = std::exchange(previous, &group);
        if (!outer || outer->front().inset_idx + 1 != group.front().inset_idx)
            continue;
        ThickLines segments;
        for (const ExtrusionLine &line : *outer)
            if (!line.is_odd && line.size() >= 2)
                append(segments, to_thick_polyline(line).thicklines());
        m_walls.resize(outer->front().inset_idx);
        m_walls.emplace_back(std::move(segments));
    }
}

bool OverhangWallOverlap::apply(ExtrusionLine &wall, ClippedWall *clipped) const
{
    if (m_params.limit <= 0. || wall.inset_idx == 0 || wall.is_odd || wall.size() < 2 ||
        wall.inset_idx > m_walls.size())
        return false;
    const WallDistancer &outer = m_walls[wall.inset_idx - 1];
    if (outer.get_lines().empty())
        return false;

    const double outer_spacing = wall.inset_idx == 1 ? m_params.outer_spacing : m_params.inner_spacing;
    const double inner_spacing = m_params.inner_spacing;
    const double limit = m_params.limit * std::min(outer_spacing, inner_spacing);
    const double reach = 0.5 * (outer_spacing + inner_spacing) + scale_(0.5);
    const ExtrusionJunctions samples = sample_overlap_wall(wall.junctions);
    const WallSupport support = sample_wall_support(samples, outer, m_support, reach);
    const double length = support.back().distance;
    if (length <= 0. || std::none_of(support.begin(), support.end(),
                                    [this](const WallSupportSample &s) { return s.unsupported > m_params.start; }))
        return false;

    const bool closed = wall.is_closed && samples.front().p == samples.back().p;
    const double transition = scale_(m_params.transition_length);
    assert(transition > 0.);
    WallOverlapProfile profile = wall_overlap_profile(support, closed, m_params.start, m_params.full, transition);
    if (!clipped)
        return widen_wall(wall, samples, profile, outer, reach, limit);

    if (closed) {
        const Point &seam = wall.front().p;
        if (!clipped->bridge_ends.count(seam))
            join_at_seam(clipped->ordinary, seam);
        // A seam inside a thin bridge is itself listed among the bridge ends.
        if (!clipped->taper_bridges)
            join_at_seam(clipped->bridges, seam);
    }
    Lines lines;
    lines.reserve(samples.size() - 1);
    for (size_t i = 1; i < samples.size(); ++i)
        lines.emplace_back(samples[i - 1].p, samples[i].p);
    const AABBTreeLines::LinesDistancer<Line> source(std::move(lines));
    bool widened = false;
    auto adjust_pieces = [&](VariableWidthLines &pieces, bool apply_taper) {
        for (ExtrusionLine &piece : pieces) {
            if (piece.size() < 2)
                continue;
            const auto points = sample_overlap_wall(piece.junctions);
            WallOverlapProfile local = piece_profile(points, source, support, profile, closed);
            const BridgeTaper taper{apply_taper && clipped->bridge_ends.count(piece.front().p) != 0,
                                    apply_taper && clipped->bridge_ends.count(piece.back().p) != 0, transition};
            widened |= widen_wall(piece, points, local, outer, reach, limit, taper);
        }
    };
    adjust_pieces(clipped->ordinary, clipped->taper_bridges);
    if (!clipped->taper_bridges)
        adjust_pieces(clipped->bridges, false);
    return widened;
}

} // namespace Slic3r::Arachne
