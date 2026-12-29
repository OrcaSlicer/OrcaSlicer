#include "FiberPerimeters.hpp"

#include "ClipperUtils.hpp"
#include "ExPolygon.hpp"
#include "GCode/FiberGCodeCheck.hpp"
#include "GCode/FiberStrandEmitter.hpp"
#include "Geometry.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "Polyline.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// Smallest radius a corner is rounded to. Below about 3 mm the round corner breaks the bend rule of the G-code check.
constexpr double MIN_CORNER_RADIUS = 3.2;
// Deviation of rounded corners from a circle before and after splitting them into chords.
constexpr double ARC_TOLERANCE   = 0.002;
constexpr double CHORD_TOLERANCE = 0.03;
// The nozzle swings at each joint. The vendor's slicer turns 9 degrees there, up to 10, whatever the radius is, so that a
// chord is 0.157 radii long: 0.37 mm at a radius of 2.4 mm, 0.9 mm at 5.7 mm and 1.84 mm at 11.7 mm. On wider curves the
// deviation from the circle is what limits the chord.
constexpr double CHORD_TURN     = 9. * PI / 180.;
constexpr double MAX_CHORD_TURN = 10. * PI / 180.;
constexpr double MIN_CHORD      = 0.3;
// Longer chords smooth the bumps of an uneven outline that would bend the fiber too tightly.
constexpr double SMOOTHING_CHORD = 1.1;
constexpr double MAX_CHORD = 3.5;
// Lines at least this long are straight. A sharper turn between shorter ones is a corner and not part of a curve.
constexpr double MIN_STRAIGHT = 4.;
constexpr double CORNER_TURN  = PI / 6.;
// First and last line of a strand. When the nozzle comes closer to the end than its lead after the cut, 1.8 mm, it goes back to
// the shorter lead. The last line is long enough to do this within it, away from the joints.
constexpr double MIN_FIRST_LINE = 1.;
constexpr double MIN_LAST_LINE  = 1.86;
// Share of the line width that a line may overlap its neighbors, fiber or walls.
constexpr double MAX_OVERLAP = 0.05;
// Strips narrower than this are not filled with plastic.
constexpr double MIN_PLASTIC_WIDTH = 0.3;

double turn_at(const Point &before, const Point &at, const Point &after)
{
    const Vec2d a = (at - before).cast<double>(), b = (after - at).cast<double>();
    return std::abs(std::atan2(cross2(a, b), a.dot(b)));
}

bool bends_too_tightly(const Points &loop)
{
    std::vector<std::pair<double, double>> points;
    points.reserve(loop.size());
    for (const Point &point : loop)
        points.emplace_back(unscale<double>(point.x()), unscale<double>(point.y()));
    return fiber_path_bends_too_tightly(points, true);
}

// Start the loop on its longest line, a quarter of the way along it. On a loop of short lines, start between two of them.
Points start_on_longest_line(const Points &loop)
{
    const size_t count  = loop.size();
    const auto   length = [&](size_t i) { return (loop[(i + 1) % count] - loop[i]).cast<double>().norm(); };
    double       longest = 0.;
    for (size_t i = 0; i < count; ++i)
        longest = std::max(longest, length(i));
    // Of lines of about the same length take the same one on every layer.
    size_t best = count;
    Point  best_middle;
    for (size_t i = 0; i < count; ++i) {
        if (length(i) < longest - scale_(0.5))
            continue;
        const Point middle = (loop[i] + loop[(i + 1) % count]) / 2;
        if (best == count || middle.y() < best_middle.y() - scale_(0.5) ||
            (middle.y() < best_middle.y() + scale_(0.5) && middle.x() < best_middle.x())) {
            best        = i;
            best_middle = middle;
        }
    }
    const Vec2d  line     = (loop[(best + 1) % count] - loop[best]).cast<double>();
    const double distance = std::max(0.25 * line.norm(), scale_(MIN_LAST_LINE + 0.01));
    Points       out;
    if (line.norm() - distance >= scale_(MIN_FIRST_LINE))
        out.push_back(loop[best] + Point((line.normalized() * distance).cast<coord_t>()));
    else
        out.push_back(loop[best]);
    for (size_t i = 1; i < count; ++i)
        out.push_back(loop[(best + i) % count]);
    if (out.front() != loop[best])
        out.push_back(loop[best]);
    return out;
}

// Replace the many short lines of each curve by equal chords. `loop` starts on a line, and corners stay.
Points split_curves(const Points &loop, double min_chord)
{
    const size_t count    = loop.size();
    const auto   at       = [&](size_t i) -> const Point & { return loop[i % count]; };
    const auto   straight = [&](size_t i) { return (at(i + 1) - at(i)).cast<double>().norm() >= scale_(MIN_STRAIGHT); };
    Points       out{loop.front()};
    for (size_t begin = 0; begin < count;) {
        size_t end  = begin + 1;
        double turn = 0.;
        // The start of the loop splits a line, which leaves short pieces on both sides of it if there is no straight one.
        if (!straight(begin))
            while (end < count && !straight(end) && turn_at(at(end - 1), at(end), at(end + 1)) < CORNER_TURN) {
                turn += turn_at(at(end - 1), at(end), at(end + 1));
                ++end;
            }
        const Points piece(loop.begin() + begin, loop.begin() + std::min(end, count - 1) + 1);
        Polyline     curve(piece);
        if (end == count)
            curve.append(loop.front());
        // The curve that closes the loop ends with a longer line.
        const bool is_last = end == count && end > begin + 1 && curve.length() > scale_(MIN_LAST_LINE + min_chord);
        if (is_last)
            curve.clip_end(scale_(MIN_LAST_LINE + 0.05));
        const double length = curve.length();
        if (end > begin + 1 && turn > 0.) {
            const double radius = unscale<double>(length) / turn;
            const double chord  = std::clamp(std::min(std::sqrt(8. * radius * CHORD_TOLERANCE), radius * CHORD_TURN), min_chord, MAX_CHORD);
            const size_t most   = std::max<size_t>(1, size_t(unscale<double>(length) / min_chord));
            // Where the curvature varies, the average radius asks for too few chords. Take the first division that is close to
            // the curve and turns evenly. If there is none, the curve is uneven itself, and being close to it has to do.
            const auto close = [&piece](const Polyline &split) {
                return std::all_of(piece.begin(), piece.end(), [&split](const Point &point) {
                    return (foot_pt(split.points, point).second - point).cast<double>().norm() < scale_(1.3 * CHORD_TOLERANCE);
                });
            };
            const auto even = [](const Polyline &split) {
                for (size_t i = 2; i < split.size(); ++i)
                    if (turn_at(split.points[i - 2], split.points[i - 1], split.points[i]) > MAX_CHORD_TURN)
                        return false;
                return true;
            };
            Polyline best;
            for (size_t chords = std::min(most, std::max<size_t>(1, size_t(std::ceil(unscale<double>(length) / chord - EPSILON)))); chords <= most;
                 chords = chords == most ? most + 1 : std::min(most, chords + std::max<size_t>(1, chords / 10))) {
                Polyline     split{curve.first_point()};
                const Points points = curve.equally_spaced_points(length / double(chords));
                for (size_t i = 1; i < points.size() && i < chords; ++i)
                    split.append(points[i]);
                split.append(curve.last_point());
                if (is_last)
                    split.append(loop.front());
                if (close(split) && even(split)) {
                    best = std::move(split);
                    break;
                }
                if (best.empty() && (chords == most || close(split)))
                    best = std::move(split);
            }
            out.insert(out.end(), best.points.begin() + 1, best.points.end() - 1);
        }
        if (end < count)
            out.push_back(loop[end]);
        begin = end;
    }
    return out;
}

class Planner
{
public:
    Planner(const ExPolygons &area, const ExPolygons *supported, const FiberPerimeterSettings &settings)
        : m_area(area), m_supported(supported), m_settings(settings), m_width(scale_(settings.line_width))
    {
        // Around a hole the chords of a curve reach a little into the wall.
        m_allowed = offset_ex(area, float(MAX_OVERLAP * m_width + scale_(0.01)));
        if (supported != nullptr)
            m_resting = offset_ex(*supported, float(scale_(0.05)));
    }

    FiberPerimeters plan()
    {
        // Loops that follow the outline or a hole. The next loop goes along the previous one, further from the walls.
        struct Chain { Polygon border; bool hole; };
        std::vector<Chain> chains;
        for (const ExPolygon &island : m_area) {
            chains.push_back({island.contour, false});
            for (const Polygon &hole : island.holes) {
                Polygon outline = hole;
                outline.make_counter_clockwise();
                chains.push_back({std::move(outline), true});
            }
        }
        for (int loop = 0; loop < m_settings.loops && !chains.empty(); ++loop) {
            const double       radius = std::max(MIN_CORNER_RADIUS, m_settings.corner_radius - loop * m_settings.line_width);
            std::vector<Chain> next;
            for (const Chain &chain : chains)
                for (const Polygon &border : offset(chain.border, float(chain.hole ? m_width / 2. : -m_width / 2.)))
                    if (border.is_counter_clockwise())
                        if (const std::optional<Points> strand = lay(border, chain.hole, radius))
                            for (Polygon &inner : offset(Polygon(*strand), float(chain.hole ? m_width / 2. : -m_width / 2.)))
                                if (inner.is_counter_clockwise())
                                    next.push_back({std::move(inner), chain.hole});
            chains = std::move(next);
        }
        return std::move(m_result);
    }

private:
    const ExPolygons             &m_area;
    const ExPolygons             *m_supported;
    const FiberPerimeterSettings &m_settings;
    const double                  m_width;
    ExPolygons                    m_allowed;
    ExPolygons                    m_resting;
    FiberPerimeters               m_result;

    // Lay a strand along the loop, with the largest corner radius that works.
    std::optional<Points> lay(const Polygon &loop, bool hole, double corner_radius)
    {
        for (double radius = corner_radius; radius > 0.; radius = radius > MIN_CORNER_RADIUS ? std::max(MIN_CORNER_RADIUS, radius - 0.6) : 0.)
            if (const std::optional<Polygon> rounded = round_corners(loop, hole, radius))
                if (std::optional<Points> strand = try_strand(*rounded))
                    return strand;
        return try_strand(loop);
    }

    // Corners are cut on the side away from the walls: the convex ones of an outline, the concave ones of a hole.
    std::optional<Polygon> round_corners(const Polygon &loop, bool hole, double radius) const
    {
        const float    delta   = float(scale_(hole ? radius : -radius));
        const Polygons rounded = offset(offset(loop, delta, jtRound, scale_(ARC_TOLERANCE)), -delta, jtRound, scale_(ARC_TOLERANCE));
        // A loop that falls apart or loses more than its corners has a narrow part, which the fiber should not skip.
        if (rounded.size() != 1)
            return {};
        for (const Point &point : loop.points)
            if (rounded.front().point_projection(point).distance_to(point) > scale_(radius))
                return {};
        return rounded.front();
    }

    // Try it: the nozzle has to follow the strand without leaving it. Faults that do not come from the shape are left for
    // the check of the finished G-code, which refuses the print instead of quietly dropping the fiber.
    bool can_be_laid(const Polyline &polyline) const
    {
        FiberStrand strand;
        strand.print_z = 1.;
        strand.closed  = true;
        for (const Point &point : polyline.points)
            strand.centerline.emplace_back(unscale(point));
        const FiberHead head{m_settings.strand.contact_radius, m_settings.strand.contact_radius_after_cut, m_settings.strand.cut_distance};
        for (const FiberViolation &violation : check_fiber_gcode(emit_fiber_strand(strand, m_settings.strand).gcode, head))
            if (violation.rule == 4 || violation.rule == 6 || violation.rule == 8 || violation.rule == 9)
                return false;
        return true;
    }

    std::optional<Points> try_strand(const Polygon &loop)
    {
        for (double min_chord : {MIN_CHORD, SMOOTHING_CHORD})
            if (std::optional<Points> strand = try_strand(loop, min_chord))
                return strand;
        return {};
    }

    std::optional<Points> try_strand(Polygon loop, double min_chord)
    {
        // Merge lines that are straight up to rounding errors.
        const Polygons simplified = loop.simplify(scale_(ARC_TOLERANCE));
        if (simplified.size() != 1 || simplified.front().size() < 3)
            return {};
        loop = simplified.front();
        if (unscale<double>(loop.length()) < m_settings.strand.min_strand_length() + 0.1 || bends_too_tightly(loop.points))
            return {};
        const Points points = split_curves(start_on_longest_line(loop.points), min_chord);
        const Polygon path(points);
        if (points.size() < 4 || unscale<double>(path.length()) < m_settings.strand.min_strand_length() + 0.1 || bends_too_tightly(points))
            return {};
        if ((points[1] - points[0]).cast<double>().norm() < scale_(MIN_FIRST_LINE) ||
            (points.front() - points.back()).cast<double>().norm() < scale_(MIN_LAST_LINE))
            return {};

        const ExPolygons covered = diff_ex(offset(path, float(m_width / 2.)), offset(path, float(-m_width / 2.)));
        // Smaller than its length suggests: the loop runs into itself.
        const double full_area = path.length() * m_width;
        if (area(covered) < (1. - MAX_OVERLAP) * full_area)
            return {};
        if (!diff_ex(covered, m_allowed).empty())
            return {};
        if (m_supported != nullptr && !diff_ex(covered, m_resting).empty())
            return {};
        const ExPolygons inner = offset_ex(covered, float(-MAX_OVERLAP * m_width));
        if (!intersection_ex(inner, m_result.covered).empty())
            return {};

        Polyline strand(points);
        strand.append(points.front());
        if (!can_be_laid(strand))
            return {};
        m_result.strands.push_back(std::move(strand));
        append(m_result.covered, covered);
        m_result.covered = union_ex(m_result.covered);
        return points;
    }
};

} // namespace

FiberPerimeters plan_fiber_perimeters(const ExPolygons &area, const ExPolygons *supported, const FiberPerimeterSettings &settings)
{
    return Planner(area, supported, settings).plan();
}

ExPolygons without_fiber(const ExPolygons &area, const ExPolygons &covered)
{
    return opening_ex(diff_ex(area, covered), float(scale_(MIN_PLASTIC_WIDTH / 2.)));
}

} // namespace Slic3r
