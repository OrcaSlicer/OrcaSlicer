#include "FiberPerimeters.hpp"

#include "AABBTreeLines.hpp"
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
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// Smallest radius a corner is rounded to. Below about 3 mm the round corner breaks the bend rule of the G-code check.
constexpr double MIN_CORNER_RADIUS = 3.2;
// Deviation of rounded corners from a circle.
constexpr double ARC_TOLERANCE = 0.002;
// How curves are split into chords.
struct ChordRule
{
    // Deviation from the curve.
    double tolerance;
    // Turn at each joint, and the largest one where the curvature varies.
    double turn;
    double max_turn;
    // Shortest chord. Longer ones smooth the bumps of an uneven outline that would bend the fiber too tightly.
    std::vector<double> min_chords;
    // The chords are shorter than the first and last line of a strand, which then get a chord of their own.
    bool   long_ends;
};
// The nozzle swings at each joint. The vendor's slicer turns 9 degrees there, up to 10, whatever the radius is, so that a
// chord is 0.157 radii long: 0.37 mm at a radius of 2.4 mm, 0.9 mm at 5.7 mm and 1.84 mm at 11.7 mm. On wider curves the
// deviation from the circle is what limits the chord.
const ChordRule SWING_CHORDS{0.03, 9. * PI / 180., 10. * PI / 180., {0.3, 1.1}, false};
// Without swings nothing speaks against short chords.
const ChordRule SMOOTH_CHORDS{0.004, 3. * PI / 180., 5. * PI / 180., {0.15, 0.4, 0.8}, true};
constexpr double MAX_CHORD = 3.5;
// Turns from here on are corners at which the nozzle swings.
constexpr double MIN_SMOOTH_CORNER    = PI / 6.;
// A smooth strand may lie this far from where it was planned.
constexpr double MAX_SMOOTH_DEVIATION = 0.04;
// Lines at least this long are straight. A sharper turn between shorter ones is a corner and not part of a curve.
constexpr double MIN_STRAIGHT = 4.;
constexpr double CORNER_TURN  = PI / 6.;
// First and last line of a strand. When the nozzle comes closer to the end than its lead after the cut, 1.8 mm, it goes back to
// the shorter lead. The last line is long enough to do this within it, away from the joints.
constexpr double MIN_FIRST_LINE = 1.;
constexpr double MIN_LAST_LINE  = 1.86;
// Share of the line width that a line may overlap its neighbors, fiber or walls.
constexpr double MAX_OVERLAP = 0.05;
// A strand passes to the loop beside it on a length of 8 mm, which bends it to a radius of 13 mm, or shorter where there is no
// room. The vendor's slicer does it within 1 to 3 mm.
constexpr double CHANGE_LENGTHS[] = {8., 5.};
constexpr int    CHANGE_STEPS     = 8;
constexpr double SMOOTH_CHANGE    = 0.3;
constexpr int    MAX_JOIN_TRIES   = 60;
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
// `ends` is whether the strand starts and ends here.
Points split_curves(const Points &loop, const ChordRule &rule, double min_chord, bool ends = true)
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
        const bool is_last = ends && end == count && end > begin + 1 && curve.length() > scale_(MIN_LAST_LINE + min_chord);
        if (is_last)
            curve.clip_end(scale_(MIN_LAST_LINE + 0.05));
        const bool is_first = ends && rule.long_ends && begin == 0 && end > begin + 1 && curve.length() > scale_(2. * MIN_FIRST_LINE);
        if (is_first)
            curve.clip_start(scale_(MIN_FIRST_LINE + 0.02));
        const double length = curve.length();
        if (end > begin + 1 && turn > 0.) {
            const double radius = unscale<double>(length) / turn;
            const double chord  = std::clamp(std::min(std::sqrt(8. * radius * rule.tolerance), radius * rule.turn), min_chord, MAX_CHORD);
            const size_t most   = std::max<size_t>(1, size_t(unscale<double>(length) / min_chord));
            // Where the curvature varies, the average radius asks for too few chords. Take the first division that is close to
            // the curve and turns evenly. If there is none, the curve is uneven itself, and being close to it has to do.
            const Points &shape = rule.long_ends ? curve.points : piece;
            const auto close = [&shape, &rule](const Polyline &split) {
                return std::all_of(shape.begin(), shape.end(), [&split, &rule](const Point &point) {
                    return (foot_pt(split.points, point).second - point).cast<double>().norm() < scale_(1.3 * rule.tolerance);
                });
            };
            const auto even = [&rule](const Polyline &split) {
                for (size_t i = 2; i < split.size(); ++i)
                    if (turn_at(split.points[i - 2], split.points[i - 1], split.points[i]) > rule.max_turn)
                        return false;
                return true;
            };
            Polyline best;
            for (size_t chords = std::min(most, std::max<size_t>(1, size_t(std::ceil(unscale<double>(length) / chord - EPSILON)))); chords <= most;
                 chords = chords == most ? most + 1 : std::min(most, chords + std::max<size_t>(1, chords / 10))) {
                Polyline     split{loop[begin]};
                split.append(curve.first_point());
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

// A closed line that is addressed by the length along it.
class Track
{
public:
    // The last point repeats the first one.
    explicit Track(const Polyline &loop)
    {
        for (const Point &point : loop.points) {
            const Vec2d position = unscale(point);
            m_lengths.push_back(m_points.empty() ? 0. : m_lengths.back() + (position - m_points.back()).norm());
            m_points.push_back(position);
        }
    }

    double length() const { return m_lengths.back(); }
    double wrap(double at) const { return at - length() * std::floor(at / length()); }

    Vec2d at(double position) const
    {
        position       = wrap(position);
        const size_t i = std::clamp<size_t>(std::upper_bound(m_lengths.begin(), m_lengths.end(), position) - m_lengths.begin(), 1, m_points.size() - 1);
        return m_points[i - 1] + (m_points[i] - m_points[i - 1]) * ((position - m_lengths[i - 1]) / (m_lengths[i] - m_lengths[i - 1]));
    }

    // Position closest to the point.
    double project(const Vec2d &point) const
    {
        double best = std::numeric_limits<double>::max(), position = 0.;
        for (size_t i = 1; i < m_points.size(); ++i) {
            const Vec2d  side  = m_points[i] - m_points[i - 1];
            const double along = std::clamp((point - m_points[i - 1]).dot(side) / side.squaredNorm(), 0., 1.);
            const double away  = (m_points[i - 1] + side * along - point).squaredNorm();
            if (away < best) {
                best     = away;
                position = m_lengths[i - 1] + along * (m_lengths[i] - m_lengths[i - 1]);
            }
        }
        return position;
    }

    // Points from one position on to another one, both included. All the way round if they are the same.
    std::vector<Vec2d> part(double from, double to) const
    {
        from                   = wrap(from);
        const double   span    = to - from - length() * std::floor((to - from) / length());
        const double   end     = from + (span < EPSILON ? length() : span);
        std::vector<Vec2d> out{at(from)};
        for (double turn : {0., length()})
            for (size_t i = 0; i + 1 < m_points.size(); ++i)
                if (m_lengths[i] + turn > from + MERGE_DISTANCE && m_lengths[i] + turn < end - MERGE_DISTANCE)
                    out.push_back(m_points[i]);
        out.push_back(at(end));
        return out;
    }

    bool straight(double from, double to) const
    {
        const Vec2d a = at(from), b = at(to);
        return std::abs((b - a).norm() - (to - from)) < 1e-4;
    }

private:
    // Splitting a line this close to its end would leave a piece too short to have a direction.
    static constexpr double MERGE_DISTANCE = 0.05;

    std::vector<Vec2d>  m_points;
    std::vector<double> m_lengths;
};

// Loops of one outline or hole that lie next to each other, by their index among the strands. The first is next to the wall.
using LoopGroups = std::vector<std::vector<size_t>>;

class Planner
{
public:
    Planner(const ExPolygons &area, const ExPolygons *supported, const FiberPerimeterSettings &settings)
        : m_area(area), m_supported(supported), m_settings(settings), m_width(scale_(settings.line_width)),
          m_gap(std::max(0., scale_(settings.spacing) - m_width))
    {
        // Around a hole the chords of a curve reach a little into the wall.
        m_allowed = offset_ex(area, float(MAX_OVERLAP * m_width + scale_(0.01)));
        if (supported != nullptr)
            m_resting = offset_ex(*supported, float(scale_(0.05)));
    }

    FiberPerimeters plan()
    {
        // Loops that follow the outline or a hole. The next loop goes along the previous one, further from the walls.
        struct Chain { Polygon border; bool hole; size_t group; };
        std::vector<Chain> chains;
        for (const ExPolygon &island : m_area) {
            chains.push_back({island.contour, false, m_groups.size()});
            m_groups.emplace_back();
            for (const Polygon &hole : island.holes) {
                Polygon outline = hole;
                outline.make_counter_clockwise();
                chains.push_back({std::move(outline), true, m_groups.size()});
                m_groups.emplace_back();
            }
        }
        for (int loop = 0; loop < m_settings.loops && !chains.empty(); ++loop) {
            const double       radius = std::max(MIN_CORNER_RADIUS, m_settings.corner_radius - loop * m_settings.line_width);
            std::vector<Chain> next;
            for (const Chain &chain : chains) {
                size_t branches = 0;
                for (const Polygon &border : offset(chain.border, float(chain.hole ? m_width / 2. : -m_width / 2.)))
                    if (border.is_counter_clockwise())
                        if (const std::optional<Points> strand = loop == 0 && m_settings.short_loops ? lay_first(border, chain.hole, radius) :
                                                                                                        lay(border, chain.hole, radius)) {
                            // Where the area parts, the first branch goes on with the group.
                            const size_t group = branches++ == 0 ? chain.group : m_groups.size();
                            if (group == m_groups.size())
                                m_groups.emplace_back();
                            m_groups[group].push_back(m_result.strands.size() - 1);
                            for (Polygon &inner : offset(Polygon(*strand), float((chain.hole ? 1. : -1.) * (m_width / 2. + m_gap))))
                                if (inner.is_counter_clockwise())
                                    next.push_back({std::move(inner), chain.hole, group});
                        }
            }
            chains = std::move(next);
        }
        if (m_settings.join_loops || m_settings.seam >= 0)
            join_loops();
        return std::move(m_result);
    }

private:
    const ExPolygons             &m_area;
    const ExPolygons             *m_supported;
    const FiberPerimeterSettings &m_settings;
    const double                  m_width;
    // Between loops side by side.
    const double                  m_gap;
    ExPolygons                    m_allowed;
    ExPolygons                    m_resting;
    FiberPerimeters               m_result;
    LoopGroups                    m_groups;
    // The strands as they are joined, without longer lines where they start and end.
    Polylines                     m_loops;

    // Put the loops of each group into one strand, or as few as possible, and move the start of each strand.
    void join_loops()
    {
        FiberPerimeters joined;
        for (const std::vector<size_t> &group : m_groups)
            for (size_t first = 0; first < group.size();) {
                size_t                  count = m_settings.join_loops ? group.size() - first : 1;
                std::optional<Polyline> strand;
                for (int tries = 1; count > 0 && !strand; ++tries) {
                    strand = join({group.begin() + first, group.begin() + first + count});
                    if (!strand)
                        // Often it is the small loops in the middle that cannot be joined.
                        count = tries > 3 && count > 5 ? count * 3 / 4 : count - 1;
                }
                if (!strand) {
                    if (too_short(m_result.strands[group[first]].length())) {
                        ++first;
                        continue;
                    }
                    strand = m_result.strands[group[first]];
                    count  = 1;
                }
                first += count;
                append(joined.covered, area_around(*strand, m_width / 2.));
                joined.strands.push_back(std::move(*strand));
            }
        joined.covered = union_ex(joined.covered);
        m_result       = std::move(joined);
    }

    // One strand along the loops, from the last one to the first one.
    std::optional<Polyline> join(const std::vector<size_t> &loops) const
    {
        std::vector<Track> tracks;
        ExPolygons         room;
        for (size_t loop : loops) {
            tracks.emplace_back(m_loops[loop]);
            append(room, area_around(m_result.strands[loop], (0.5 + MAX_OVERLAP) * m_width + 0.5 * m_gap));
        }
        room = union_ex(room);

        // Places for the end of the strand on the first loop, those nearest to the wanted one first.
        const Track        &outer  = tracks.front();
        const double        golden = 0.6180339887498949;
        const double        wanted = m_settings.seam < 0 ? 0. : outer.length() * (m_settings.seam * golden - std::floor(m_settings.seam * golden));
        std::vector<double> places;
        const int           steps  = std::max(1, int(outer.length() / 4.));
        for (int i = 0; i <= steps; ++i)
            for (int side : {1, -1})
                if (i > 0 || side > 0)
                    places.push_back(wanted + side * i * 0.5 * outer.length() / steps);
        // On straight lines if there is room, and with a gentle change to the next loop.
        int tries = 0;
        for (bool straight : {true, false})
            for (double change : CHANGE_LENGTHS)
                for (double place : places) {
                    // As gentle between loops that are further apart.
                    const double length = tracks.size() > 1 ? change * std::sqrt(1. + m_gap / m_width) : 0.;
                    if (straight != outer.straight(place - length - MIN_LAST_LINE - 0.1, place + MIN_FIRST_LINE + 0.1))
                        continue;
                    const std::optional<Polyline> strand = join_at(tracks, place, length);
                    if (!strand)
                        continue;
                    if (++tries > MAX_JOIN_TRIES)
                        return {};
                    if (diff_ex(area_around(*strand, m_width / 2.), room).empty() && fiber_can_be_laid(*strand, true, m_settings.strand))
                        return strand;
                }
        return {};
    }

    // The strand passes from loop to loop within `change` mm before the place on the next loop where that one begins.
    std::optional<Polyline> join_at(const std::vector<Track> &tracks, double place, double change) const
    {
        const double        width  = unscale<double>(m_width + m_gap);
        const bool          smooth = m_settings.strand.smooth_curves;
        const int           steps  = smooth ? std::max(CHANGE_STEPS, int(std::ceil(change / SMOOTH_CHANGE))) : CHANGE_STEPS;
        std::vector<double> begins{place};
        for (size_t i = 1; i < tracks.size(); ++i)
            begins.push_back(tracks[i].project(tracks[i - 1].at(begins.back())));

        std::vector<Vec2d> path;
        for (size_t i = tracks.size(); i-- > 1;) {
            const Track       &from = tracks[i], &to = tracks[i - 1];
            std::vector<Vec2d> crossing;
            double             leave = 0.;
            for (int step = 0; step <= steps; ++step) {
                const double share   = double(step) / steps;
                const Vec2d  target  = to.at(begins[i - 1] - change * (1. - share));
                const double beside  = from.project(target);
                const Vec2d  source  = from.at(beside);
                // The loops have to be side by side here.
                if (std::abs((target - source).norm() - width) > 0.1 * width)
                    return {};
                if (step == 0)
                    leave = beside;
                // Leave and arrive in the direction of the loops.
                crossing.push_back(source + (target - source) * (share * share * (3. - 2. * share)));
            }
            const std::vector<Vec2d> loop = from.part(begins[i], leave);
            path.insert(path.end(), loop.begin() + (path.empty() ? 0 : 1), loop.end());
            path.insert(path.end(), crossing.begin() + 1, crossing.end());
        }
        const std::vector<Vec2d> loop = tracks.front().part(place, place - change);
        path.insert(path.end(), loop.begin() + (path.empty() ? 0 : 1), loop.end());

        // Longer lines at both ends, also on a curve.
        while (path.size() > 3 && (path[1] - path[0]).norm() < MIN_FIRST_LINE)
            path.erase(path.begin() + 1);
        while (path.size() > 3 && (path.back() - path[path.size() - 2]).norm() < MIN_LAST_LINE + 0.01)
            path.erase(path.end() - 2);
        if (smooth && tracks.size() > 1 && path.size() > 4) {
            // On a curve such a line meets the next one at an angle. Halve it by turning the line at the end of the strand.
            const auto turned = [](const Vec2d &end, const Vec2d &joint, const Vec2d &next) {
                const Vec2d line = joint - end;
                return Vec2d(joint - (line.normalized() + (next - joint).normalized()).normalized() * line.norm());
            };
            const auto is_curve = [](const Vec2d &a, const Vec2d &b, const Vec2d &c) {
                return std::abs(std::atan2(cross2(Vec2d(b - a), Vec2d(c - b)), (b - a).dot(c - b))) < 0.5;
            };
            const size_t n = path.size();
            if (is_curve(path[0], path[1], path[2]))
                path[0] = turned(path[0], path[1], path[2]);
            if (is_curve(path[n - 3], path[n - 2], path[n - 1]))
                path[n - 1] = turned(path[n - 1], path[n - 2], path[n - 3]);
        }
        Polyline strand;
        for (const Vec2d &point : path)
            strand.points.emplace_back(scaled<coord_t>(point));
        return strand;
    }

    // The border of an infill follows the fiber perimeters, with a notch where they change from loop to loop. All other loops
    // follow the first one, so where it cannot be laid into the notch it keeps clear of it. Plastic fills the rest.
    std::optional<Points> lay_first(const Polygon &loop, bool hole, double radius)
    {
        if (std::optional<Points> strand = lay(loop, hole, radius))
            return strand;
        for (double distance : {0.25, 0.5, 1., 2.}) {
            // Out again half the way: that rounds the corners that point into the area.
            const float    delta   = float(scale_(hole ? distance : -distance) * 2.);
            const Polygons rounded = offset(offset(loop, delta, jtRound, scale_(ARC_TOLERANCE)), -delta / 2.f, jtRound, scale_(ARC_TOLERANCE));
            if (rounded.size() != 1)
                return {};
            if (std::optional<Points> strand = lay(rounded.front(), hole, radius))
                return strand;
        }
        return {};
    }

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

    bool too_short(double scaled_length) const { return unscale<double>(scaled_length) < m_settings.strand.min_strand_length() + 0.1; }

    std::optional<Points> try_strand(const Polygon &loop)
    {
        const ChordRule &rule = m_settings.strand.smooth_curves ? SMOOTH_CHORDS : SWING_CHORDS;
        for (double min_chord : rule.min_chords)
            if (std::optional<Points> strand = try_strand(loop, rule, min_chord))
                return strand;
        return {};
    }

    std::optional<Points> try_strand(Polygon loop, const ChordRule &rule, double min_chord)
    {
        // Merge lines that are straight up to rounding errors.
        const Polygons simplified = loop.simplify(scale_(ARC_TOLERANCE));
        if (simplified.size() != 1 || simplified.front().size() < 3)
            return {};
        loop = simplified.front();
        if ((!m_settings.short_loops && too_short(loop.length())) || bends_too_tightly(loop.points))
            return {};
        const Points points = split_curves(start_on_longest_line(loop.points), rule, min_chord);
        const Polygon path(points);
        if (points.size() < 4 || (!m_settings.short_loops && too_short(path.length())) || bends_too_tightly(points))
            return {};
        if ((points[1] - points[0]).cast<double>().norm() < scale_(MIN_FIRST_LINE) ||
            (points.front() - points.back()).cast<double>().norm() < scale_(MIN_LAST_LINE))
            return {};

        if (m_settings.strand.smooth_curves)
            // Joints that are neither smooth nor a corner come from chords too long for the curve, which hide how tight it is.
            for (size_t i = 0; i < points.size(); ++i) {
                const double turn = turn_at(points[i], points[(i + 1) % points.size()], points[(i + 2) % points.size()]);
                if (turn > FiberStrandSettings::MAX_SMOOTH_TURN && turn < MIN_SMOOTH_CORNER)
                    return {};
            }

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
        if (!too_short(path.length()) && !fiber_can_be_laid(strand, true, m_settings.strand))
            return {};
        if (rule.long_ends) {
            Points even = split_curves(start_on_longest_line(loop.points), rule, min_chord, false);
            even.push_back(even.front());
            m_loops.emplace_back(std::move(even));
        } else
            m_loops.push_back(strand);
        m_result.strands.push_back(std::move(strand));
        append(m_result.covered, covered);
        m_result.covered = union_ex(m_result.covered);
        return points;
    }
};

} // namespace

ExPolygons area_around(const Polyline &line, double distance)
{
    if (line.first_point() != line.last_point())
        return union_ex(offset(line, float(distance), jtMiter, 3., etOpenButt));
    const Polygon loop(Points(line.points.begin(), line.points.end() - 1));
    return diff_ex(offset(loop, float(distance)), offset(loop, float(-distance)));
}

// Faults that do not come from the shape are left for the check of the finished G-code, which refuses the print instead of
// quietly dropping the fiber.
bool fiber_can_be_laid(const Polyline &line, bool closed, const FiberStrandSettings &settings)
{
    if (unscale<double>(line.length()) < settings.min_strand_length())
        return false;
    FiberStrand strand;
    strand.print_z = 1.;
    strand.closed  = closed;
    for (const Point &point : line.points)
        strand.centerline.emplace_back(unscale(point));
    const FiberHead head{settings.contact_radius, settings.contact_radius_after_cut, settings.cut_distance};
    const std::string gcode = emit_fiber_strand(strand, settings).gcode;
    for (const FiberViolation &violation : check_fiber_gcode(gcode, head))
        if (violation.rule == 4 || violation.rule == 6 || violation.rule == 8 || violation.rule == 9)
            return false;
    if (settings.smooth_curves) {
        // The check of the G-code cannot know where the fiber should be. Both ways, so that no part is left out either.
        Polyline laid;
        for (const auto &[x, y] : smooth_fiber_path(gcode, head))
            laid.append(Point::new_scale(x, y));
        if (laid.size() < 2 || std::abs(unscale<double>(laid.length() - line.length())) > 0.1 + 0.001 * unscale<double>(line.length()))
            return false;
        const auto close = [](const Polyline &path, const Polyline &other) {
            const AABBTreeLines::LinesDistancer<Line> distance(other.lines());
            return std::all_of(path.points.begin(), path.points.end(), [&distance](const Point &point) {
                return std::abs(distance.distance_from_lines<false>(point)) < scale_(MAX_SMOOTH_DEVIATION);
            });
        };
        if (!close(laid, line) || !close(line, laid))
            return false;
    }
    return true;
}

FiberPerimeters plan_fiber_perimeters(const ExPolygons &area, const ExPolygons *supported, const FiberPerimeterSettings &settings)
{
    return Planner(area, supported, settings).plan();
}

ExPolygons without_fiber(const ExPolygons &area, const ExPolygons &covered)
{
    return opening_ex(diff_ex(area, covered), float(scale_(MIN_PLASTIC_WIDTH / 2.)));
}

} // namespace Slic3r
