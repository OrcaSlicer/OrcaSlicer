#include "AkdWalls.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <optional>
#include <tuple>
#include <utility>
#include <vector>

#include "AABBTreeLines.hpp"
#include "Arachne/WallToolPaths.hpp"
#include "Arachne/utils/ExtrusionJunction.hpp"
#include "Arachne/utils/ExtrusionLine.hpp"
#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "ExPolygon.hpp"
#include "Geometry/ConvexHull.hpp"
#include "Line.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "Polyline.hpp"
#include "libslic3r.h"

namespace Slic3r {

using Arachne::ExtrusionJunction;
using Arachne::ExtrusionLine;
using Arachne::VariableWidthLines;

namespace {

// Two sides face each other, and share the space between them, up to this angle (30 degrees). A wider wedge is a corner:
// the walls turn in it and leave no gap.
constexpr double facing_cos = 0.86603;
// A side facing a point ends where the circle between them touches its end this far from square (20 degrees).
constexpr double end_cos    = 0.93969;
// Consecutive edges count as one curve up to this angle (30 degrees).
constexpr double curve_cos  = 0.86603;
// Keeps corners sharp down to that angle where walls too close to each other are removed.
constexpr double corner_miter_limit = 6.;
// Walls of the maximum width that fill all but this share of a part leave the rest open, as a line there would make them narrow.
constexpr double max_open_share = 0.05;
// Widths are rounded to this, so that noise does not split a wall into many short paths.
const coord_t    width_step = scaled<coord_t>(0.005);

constexpr double unknown = -1.;
constexpr double open    = std::numeric_limits<double>::infinity();

// How the space across a part is shared by the walls of both of its sides.
struct Sharing
{
    AkdWallsParams::Width width;
    // The walls each side may still get.
    int    loops;
    // From this thickness on something else fills the middle.
    double open_from;
    // From this thickness on the walls are nominal.
    double nominal_from;
    // Between these thicknesses the walls widen by what the next ones cannot fill.
    double widen_from = 0.;
    double widen_to   = 0.;
    // What this wall and all the next ones take of one side when nominal.
    double nominal_depth = 0.;
    // A shorter side with room for infill between thin parts is the view along another part, as at a bend or a junction.
    double view_length   = 0.;

    int open_level() const { return loops + 1; }

    // From this thickness on there is room beside the walls whatever their width.
    double room_from() const { return std::max({ open_from, nominal_from, widen_to }); }

    // The walls of each side at a thickness, or open_level(). The fewest that fill it, as wider walls are better than
    // one more loop.
    int level(double thickness) const { return limited(thickness, std::ceil(thickness / (2. * width.max) - EPSILON)); }
    // The same with walls close to the nominal width.
    int nominal_level(double thickness) const { return limited(thickness, std::round(thickness / (2. * width.nominal))); }

    int limited(double thickness, double walls) const
    {
        if (thickness >= open_from)
            return open_level();
        const int count = std::clamp(int(walls), 1, loops);
        return count > 1 && thickness < 2. * count * width.min ? count - 1 : count;
    }

    bool fits(double thickness, int level) const
    {
        if (level == open_level())
            return thickness >= open_from;
        // Away from the minimum, where smoothing would leave a wall too narrow to stay.
        return thickness <= 2. * level * width.max && (level == 1 || thickness >= 2. * level * std::min(1.15 * width.min, double(width.nominal)));
    }

    // Walls of the minimum width that overlap are removed by the caller.
    double wall_width(double thickness, int level) const
    {
        // Between both, the walls leave the room that is missing for the next ones.
        if (level == open_level() && thickness > widen_from && thickness < widen_to)
            return std::min(width.nominal + 0.5 * (thickness - widen_from), double(width.max));
        if (level == open_level())
            return std::clamp(width.nominal - 0.5 * (nominal_from - thickness), double(width.min), double(width.nominal));
        return std::clamp(thickness / (2. * level), double(width.min), double(width.max));
    }
};

struct Sample
{
    Point  point;
    // Towards the material, zero at a corner.
    Vec2d  normal;
    double thickness = unknown;
    // Where the circle that measures the thickness touches the facing side.
    Point  facing;
    int    level     = 0;
    double width     = 0.;
    // Whether there is room for infill beside the walls.
    bool   room      = false;
    // The walls change at this corner from this width to that of the next sample.
    bool   step      = false;
};
using Samples = std::vector<Sample>;

Vec2d left_normal(const Point &a, const Point &b)
{
    const Vec2d v = (b - a).cast<double>();
    return Vec2d(-v.y(), v.x()).normalized();
}

Samples sample_contour(const Points &points, double step)
{
    Samples out;
    const size_t n = points.size();
    for (size_t i = 0; i < n; ++i) {
        const Point &prev = points[(i + n - 1) % n];
        const Point &here = points[i];
        const Point &next = points[(i + 1) % n];
        const Vec2d  in   = left_normal(prev, here);
        const Vec2d  on   = left_normal(here, next);
        out.push_back({here, in.dot(on) > curve_cos ? Vec2d((in + on).normalized()) : Vec2d(Vec2d::Zero())});
        const Vec2d  edge = (next - here).cast<double>();
        const int    cuts = int(std::ceil(edge.norm() / step));
        for (int cut = 1; cut < cuts; ++cut)
            out.push_back({here + (edge * (double(cut) / cuts)).cast<coord_t>(), on});
    }
    return out;
}

// Sets the thickness to the diameter of the circle that touches the contour at the sample and a side facing it: open if
// no side faces it within max_thickness, unknown next to a corner.
void measure_thickness(Sample &sample, const AABBTreeLines::LinesDistancer<Line> &contours, double max_thickness)
{
    if (sample.normal == Vec2d::Zero())
        return;
    const Vec2d  p          = sample.point.cast<double>();
    const Vec2d &n          = sample.normal;
    const double max_radius = 0.5 * max_thickness;
    double       radius     = max_radius;
    bool         at_corner  = false;
    for (const size_t idx : contours.all_lines_in_radius((p + n * max_radius).cast<coord_t>(), max_radius)) {
        const Line  &line   = contours.get_line(idx);
        const Vec2d  facing = left_normal(line.a, line.b);
        const double cos    = -n.dot(facing);
        if (cos < facing_cos)
            continue;
        const Vec2d  a        = line.a.cast<double>();
        const Vec2d  b        = line.b.cast<double>();
        const double distance = (p - a).dot(facing);
        if (distance <= 0.)
            continue;
        double       r     = distance / (1. + cos);
        const Vec2d  touch = p + n * r - facing * r;
        const double t     = (touch - a).dot(b - a) / (b - a).squaredNorm();
        bool         past  = false;
        if (t < 0. || t > 1.) {
            const Vec2d  to_end = (t < 0. ? a : b) - p;
            const double ahead  = to_end.dot(n);
            if (ahead <= 0.)
                continue;
            r = to_end.squaredNorm() / (2. * ahead);
            // On a curve the next edge goes on from there, at a bend the side ends.
            past = (n * r - to_end).dot(facing) < end_cos * r;
        }
        if (r < radius) {
            radius        = r;
            at_corner     = past;
            sample.facing = (p + (n - facing) * r).cast<coord_t>();
        }
    }
    if (at_corner)
        return;
    // The circle may cross a side that does not face the sample. Near its centre that is a corner.
    const double clearance = contours.distance_from_lines<false>((p + n * radius).cast<coord_t>());
    if (radius < max_radius)
        sample.thickness = clearance > 0.5 * radius ? 2. * radius : unknown;
    else
        sample.thickness = clearance > 0.95 * radius ? open : unknown;
}

// The largest circle inside the contours that touches them at a point, whatever else it touches.
struct InscribedCircle
{
    double diameter;
    // Where it touches something else, seen from the point.
    Vec2d  touch     = Vec2d::Zero();
    bool   at_corner = false;
};

InscribedCircle inscribed_circle(const Point &point, const Vec2d &normal, const AABBTreeLines::LinesDistancer<Line> &contours, double max_diameter)
{
    const Vec2d     p = point.cast<double>();
    InscribedCircle out{ max_diameter };
    const auto      shrink = [&out](double diameter, const Vec2d &touch, bool at_corner) {
        if (diameter < out.diameter)
            out = { diameter, touch, at_corner };
    };
    for (const size_t idx : contours.all_lines_in_radius((p + normal * (0.5 * max_diameter)).cast<coord_t>(), 0.5 * max_diameter)) {
        const Line  &line   = contours.get_line(idx);
        const Vec2d  a      = line.a.cast<double>() - p, b = line.b.cast<double>() - p;
        const Vec2d  facing = left_normal(line.a, line.b);
        // The circle touches the line itself or one of its ends.
        if (const double turn = 1. - normal.dot(facing), distance = -a.dot(facing); turn > EPSILON && distance > SCALED_EPSILON) {
            const Vec2d touch = (normal - facing) * (distance / turn);
            if (const double t = (touch - a).dot(b - a); t >= 0. && t <= (b - a).squaredNorm())
                shrink(2. * distance / turn, touch, false);
        }
        for (const Vec2d &end : { a, b })
            if (const double ahead = end.dot(normal); ahead > SCALED_EPSILON)
                shrink(end.squaredNorm() / ahead, end, true);
    }
    return out;
}

double step_length(const Samples &samples, size_t i)
{
    return (samples[(i + 1) % samples.size()].point - samples[i].point).cast<double>().norm();
}

// Where the lines at these distances inside both edges of a corner cross.
Vec2d offset_corner(const Point &before, const Point &corner, const Point &after, double distance_before, double distance_after)
{
    const Vec2d  in  = left_normal(before, corner);
    const Vec2d  on  = left_normal(corner, after);
    const double dot = in.dot(on);
    return corner.cast<double>() + (in * (distance_before - dot * distance_after) + on * (distance_after - dot * distance_before)) / (1. - dot * dot);
}

// Whether the contour turns by more than 40 degrees, apart from small steps in it. At a flatter corner lines of different
// widths cross far from it.
bool is_sharp(const Samples &samples, size_t i)
{
    const size_t n    = samples.size();
    const auto   away = [&samples, i, n](size_t step) {
        size_t at = (i + step) % n;
        while (at != i && (samples[at].point - samples[i].point).cast<double>().squaredNorm() < Slic3r::sqr(scaled<double>(0.1)))
            at = (at + step) % n;
        return samples[at].point;
    };
    return left_normal(away(n - 1), samples[i].point).dot(left_normal(samples[i].point, away(1))) < 0.76604;
}

// Whether the part narrows by more than 18 degrees here.
bool in_sharp_taper(const Sample &sample)
{
    const Vec2d across = (sample.facing - sample.point).cast<double>();
    return across.dot(sample.normal) < 0.98769 * across.norm();
}

// Keeps the walls of thin parts wide past a junction or around a bend, where they see along another part.
void ignore_views(Samples &samples, const Sharing &sharing, const AABBTreeLines::LinesDistancer<Line> &contours)
{
    const size_t n    = samples.size();
    const auto   thin = [&samples, &sharing, n](size_t i) { return samples[i % n].thickness != unknown && samples[i % n].thickness < sharing.room_from(); };
    const auto   wide = [&samples, &sharing, n](size_t i) {
        const double thickness = samples[i % n].thickness;
        return sharing.wall_width(thickness, sharing.level(thickness)) > sharing.width.nominal;
    };
    for (size_t i = 0; i < n; ++i) {
        if (! thin(i) || thin(i + 1) || ! wide(i))
            continue;
        double longest = 0., length = 0., facing = 0.;
        size_t count   = 1;
        for (; count < n && ! thin(i + count); ++count) {
            const size_t at = (i + count) % n;
            length += step_length(samples, (at + n - 1) % n);
            longest = std::max(longest, length);
            if (samples[at].normal == Vec2d::Zero() && is_sharp(samples, at))
                length = 0.;
            // A side a little further away leaves real room.
            Sample further = samples[at];
            further.thickness = unknown;
            measure_thickness(further, contours, 1.5 * sharing.room_from());
            if (further.thickness != unknown && further.thickness != open)
                facing += step_length(samples, at);
        }
        longest = std::max(longest, length + step_length(samples, (i + count - 1) % n));
        if (longest < sharing.view_length && facing < sharing.width.nominal && wide(i + count))
            for (size_t k = 1; k < count; ++k)
                samples[(i + k) % n].thickness = unknown;
    }
}

// Where a corner points at a side, the last walls may leave a strip in the neck between them, with room for infill before and
// after it. Measures the thickness on both sides there, if walls within the limits close the strip. Returns whether it did.
bool measure_necks(Samples &samples, const Sharing &sharing, const AABBTreeLines::LinesDistancer<Line> &contours)
{
    if (sharing.nominal_depth > sharing.width.nominal)
        return false;
    const size_t n       = samples.size();
    const auto   is_open = [&samples, n](size_t i) { return samples[i % n].thickness == open; };
    std::vector<std::pair<size_t, InscribedCircle>> necks;
    for (size_t i = 0; i < n; ++i) {
        if (! is_open(i) || is_open(i + 1))
            continue;
        size_t count = 1;
        while (samples[(i + count) % n].thickness == unknown)
            ++count;
        if (! is_open(i + count))
            continue;
        for (size_t k = 1; k < count; ++k) {
            const size_t at     = (i + k) % n;
            Vec2d        normal = samples[at].normal;
            const bool   corner = normal == Vec2d::Zero();
            if (corner) {
                const Vec2d in = left_normal(samples[(at + n - 1) % n].point, samples[at].point), on = left_normal(samples[at].point, samples[(at + 1) % n].point);
                // Only a corner that points into the part.
                if (cross2(in, on) >= 0. || in.dot(on) < -0.99)
                    continue;
                normal = (in + on).normalized();
            }
            const InscribedCircle circle = inscribed_circle(samples[at].point, normal, contours, 2. * sharing.width.max);
            // The other side is up to 45 degrees off square, as one further off belongs to another corner beside this point.
            // Between two corners the strip is usually too short for gap fill, so infill goes on through it.
            if (corner != circle.at_corner && circle.diameter > 2. * sharing.width.nominal && circle.diameter < 2. * sharing.width.max &&
                circle.touch.dot(normal) > 0.85 * circle.diameter)
                necks.emplace_back(at, circle);
        }
    }
    for (const auto &[at, circle] : necks)
        // The sides of a corner are as close to the other side as the corner itself.
        for (const size_t i : samples[at].normal == Vec2d::Zero() ? std::vector<size_t>{ (at + n - 1) % n, at, (at + 1) % n } : std::vector<size_t>{ at }) {
            samples[i].thickness = circle.diameter;
            samples[i].facing    = samples[at].point + circle.touch.cast<coord_t>();
        }
    return ! necks.empty();
}

// Keeps the wall count up to the end of a side whose last samples are only slightly thicker than these walls fill.
void hold_levels(Samples &samples, const Sharing &sharing)
{
    const size_t n = samples.size();
    for (const bool forward : { true, false })
        for (size_t i = 0; i < n; ++i) {
            const auto at      = [&samples, i, n, forward](size_t k) -> Sample & { return samples[(forward ? i + k : i + n - k) % n]; };
            const int  level   = at(0).level;
            const auto exceeds = [&sharing, level](const Sample &sample) {
                const double most = sample.level == sharing.open_level() ? sharing.open_from : 2. * level * sharing.width.max;
                return sample.thickness != unknown && sample.level == level + 1 && sample.thickness < 1.02 * most;
            };
            size_t count = 1;
            while (count < n && exceeds(at(count)))
                ++count;
            if (at(0).thickness != unknown && (at(count).thickness == unknown || at(count).level <= level))
                for (size_t k = 1; k < count; ++k)
                    at(k).level = level;
        }
}

// Turns stretches of another wall count into the count beside them when they are too short to be worth the change.
void merge_short_stretches(Samples &samples, const Sharing &sharing, double min_length)
{
    struct Stretch { size_t begin, count; double length; };
    const size_t n = samples.size();
    while (true) {
        size_t first = 0;
        while (first < n && samples[first].level == samples[(first + n - 1) % n].level)
            ++first;
        if (first == n)
            return;
        std::vector<Stretch> stretches;
        for (size_t k = 0; k < n; ++k) {
            const size_t i = (first + k) % n;
            if (k == 0 || samples[i].level != samples[(i + n - 1) % n].level)
                stretches.push_back({i, 0, 0.});
            ++stretches.back().count;
            stretches.back().length += step_length(samples, i);
        }
        std::vector<size_t> order;
        for (size_t s = 0; s < stretches.size(); ++s)
            if (stretches[s].length < (samples[stretches[s].begin].level == sharing.open_level() ? std::min(min_length, 1.5 * sharing.open_from) : min_length))
                order.push_back(s);
        std::sort(order.begin(), order.end(), [&stretches](size_t a, size_t b) { return stretches[a].length < stretches[b].length; });
        bool changed = false;
        for (const size_t s : order) {
            const Stretch &stretch = stretches[s];
            const Stretch &before  = stretches[(s + stretches.size() - 1) % stretches.size()];
            const Stretch &after   = stretches[(s + 1) % stretches.size()];
            for (const Stretch *beside : { before.length > after.length ? &before : &after, before.length > after.length ? &after : &before }) {
                const int level = samples[beside->begin].level;
                // The view along another part of the outline, as at a bend or a junction, is no room for infill.
                const bool junction = samples[stretch.begin].level == sharing.open_level();
                bool       fits     = true;
                for (size_t k = 0; k < stretch.count && fits && ! junction; ++k) {
                    const double thickness = samples[(stretch.begin + k) % n].thickness;
                    fits = thickness == unknown || sharing.fits(thickness, level);
                }
                if (! fits)
                    continue;
                for (size_t k = 0; k < stretch.count; ++k) {
                    Sample &sample = samples[(stretch.begin + k) % n];
                    sample.level = level;
                    if (junction)
                        sample.thickness = unknown;
                }
                changed = true;
                break;
            }
            if (changed)
                break;
        }
        if (! changed) {
            // At a bend a short stretch may face along the next part, where wide walls would leave a pocket.
            for (const size_t s : order)
                for (size_t k = 0; k < stretches[s].count; ++k)
                    if (Sample &sample = samples[(stretches[s].begin + k) % n]; sample.thickness != unknown && sample.thickness != open)
                        sample.level = sharing.nominal_level(sample.thickness);
            return;
        }
    }
}

// Merging can leave facing sides with different wall counts. Both then take the count of the thickness between them.
void agree_across(std::vector<Samples> &all, const Sharing &sharing, const AABBTreeLines::LinesDistancer<Line> &sample_lines)
{
    std::vector<int> levels;
    for (const Samples &samples : all)
        for (const Sample &sample : samples)
            levels.push_back(sample.level);
    for (Samples &samples : all)
        for (Sample &sample : samples)
            if (sample.thickness != unknown && sample.thickness != open &&
                levels[std::get<1>(sample_lines.distance_from_lines_extra<false>(sample.facing))] != sample.level)
                sample.level = sharing.level(sample.thickness);
}

// Which of the samples between two is the sharpest corner, 0 if none is sharp.
size_t sharpest_corner(const Samples &samples, size_t from, size_t gap)
{
    const size_t n     = samples.size();
    size_t       found = 0;
    double       least = 1.;
    for (size_t j = 1; j < gap; ++j)
        if (const size_t i = (from + j) % n; samples[i].normal == Vec2d::Zero() && is_sharp(samples, i))
            if (const double cos = left_normal(samples[(i + n - 1) % n].point, samples[i].point).dot(left_normal(samples[i].point, samples[(i + 1) % n].point)); cos < least) {
                least = cos;
                found = j;
            }
    return found;
}

// Gives the samples of a corner the widths between those of its sides. Where a thin part ends at the corner, its walls
// stay wide up to there and the width changes at the corner, and so it does where the wall count changes.
void bridge_corners(Samples &samples, double room_from, double min_step)
{
    const size_t n = samples.size();
    size_t first = 0;
    while (first < n && samples[first].thickness == unknown)
        ++first;
    for (Sample &sample : samples)
        sample.room = sample.thickness >= room_from;
    for (size_t k = 0; k < n;) {
        const size_t from = (first + k) % n;
        size_t       gap  = 1;
        double       length = step_length(samples, from);
        while (samples[(from + gap) % n].thickness == unknown) {
            length += step_length(samples, (from + gap) % n);
            ++gap;
        }
        const size_t to = (from + gap) % n;
        if (samples[from].room != samples[to].room || samples[from].level != samples[to].level) {
            const bool wider_before = samples[from].room != samples[to].room ? samples[from].room : samples[from].level > samples[to].level;
            // The first corner after the thin part.
            size_t corner = 0;
            for (size_t j = 1; j < gap && corner == 0; ++j)
                if (const size_t at = wider_before ? gap - j : j; is_sharp(samples, (from + at) % n))
                    corner = at;
            for (size_t j = 1; j < gap; ++j) {
                Sample &sample = samples[(from + j) % n];
                const bool before = corner == 0 ? wider_before : j <= corner;
                sample.width = samples[before ? from : to].width;
                sample.room  = samples[before ? from : to].room;
                sample.step  = corner != 0 && j == corner;
            }
        } else if (const size_t corner = sharpest_corner(samples, from, gap); corner != 0 && std::abs(samples[from].width - samples[to].width) > min_step) {
            for (size_t j = 1; j < gap; ++j) {
                Sample &sample = samples[(from + j) % n];
                sample.width = samples[j <= corner ? from : to].width;
                sample.room  = samples[from].room;
                sample.step  = j == corner;
            }
        } else {
            double at = 0.;
            for (size_t j = 1; j < gap; ++j) {
                at += step_length(samples, (from + j - 1) % n);
                Sample &sample = samples[(from + j) % n];
                sample.width = samples[from].width + (samples[to].width - samples[from].width) * (length > 0. ? at / length : 0.);
                sample.room  = samples[from].room;
            }
        }
        k += gap;
    }
}

// Widens the walls in the joint of thin parts, where they are further apart, if that closes the pocket between them. Returns
// whether it did.
bool fill_joints(Samples &samples, const Sharing &sharing, const AABBTreeLines::LinesDistancer<Line> &contours)
{
    bool         filled = false;
    const size_t n      = samples.size();
    const auto   known  = [&samples, n](size_t i) { return samples[i % n].thickness != unknown; };
    for (size_t i = 0; i < n; ++i) {
        if (! known(i) || known(i + 1))
            continue;
        size_t count = 1;
        while (! known(i + count))
            ++count;
        const Sample &from = samples[i], &to = samples[(i + count) % n];
        if (from.level > sharing.loops || from.level != to.level || from.room || to.room)
            continue;
        const double        most = 2. * from.level * sharing.width.max;
        std::vector<double> circles(count, 0.);
        for (size_t k = 1; k < count; ++k) {
            // At a corner a wider wall would close the thin part beside it.
            if (const Sample &sample = samples[(i + k) % n]; sample.normal != Vec2d::Zero())
                circles[k] = inscribed_circle(sample.point, sample.normal, contours, 1.2 * most).diameter;
        }
        const double widest = *std::max_element(circles.begin(), circles.end());
        // Otherwise there is no pocket, or infill has room in it.
        if (widest < 1.15 * 2. * from.level * std::max(from.width, to.width) || widest > 1.1 * most)
            continue;
        for (size_t k = 1; k < count; ++k)
            samples[(i + k) % n].width = std::max(samples[(i + k) % n].width, std::min(circles[k], most) / (2. * from.level));
        filled = true;
    }
    return filled;
}

// A corner where a thin part ends on one of its sides.
struct ThinEnd
{
    Point before, corner, after;
    // Whether the thin part is before the corner.
    bool  thin_before;

    // Where the innermost wall at the corner ends on its inner side.
    Vec2d reach(double thickness, double nominal_depth) const
    {
        return offset_corner(before, corner, after, thin_before ? 0.5 * thickness : nominal_depth, thin_before ? nominal_depth : 0.5 * thickness);
    }
};

void append_thin_ends(const Samples &samples, std::vector<ThinEnd> &out)
{
    const size_t n = samples.size();
    for (size_t i = 0; i < n; ++i)
        if (samples[i].step && samples[i].room != samples[(i + 1) % n].room) {
            const Point &before = samples[(i + n - 1) % n].point, &corner = samples[i].point, &after = samples[(i + 1) % n].point;
            // The offset cuts sharper corners short.
            if (1. + left_normal(before, corner).dot(left_normal(corner, after)) >= 2. / Slic3r::sqr(DefaultMiterLimit))
                out.push_back({ before, corner, after, ! samples[i].room });
        }
}

// Where a thin part ends askew, the wall of one side goes on past the end of the other. Keeps the walls of the side that
// ended first wide until there, or up to their own corner.
void extend_thin_ends(Samples &samples, const std::vector<ThinEnd> &ends, const Sharing &sharing)
{
    const size_t n = samples.size();
    for (const bool forward : { false, true }) {
        const auto neighbour = [n, forward](size_t i, size_t k) { return forward ? (i + k) % n : (i + n - k) % n; };
        std::vector<size_t> last;
        for (size_t i = 0; i < n; ++i)
            if (const Sample &next = samples[neighbour(i, 1)]; ! samples[i].room && next.room && ! (forward ? samples[i] : next).step && samples[i].thickness != unknown)
                last.push_back(i);
        for (const size_t i : last) {
            const Sample from = samples[i];
            const auto   end  = std::min_element(ends.begin(), ends.end(), [&from](const ThinEnd &a, const ThinEnd &b) {
                return (a.corner - from.facing).cast<double>().squaredNorm() < (b.corner - from.facing).cast<double>().squaredNorm(); });
            if (end == ends.end() || (end->corner - from.facing).cast<double>().norm() > sharing.width.nominal)
                continue;
            const Vec2d  start = from.point.cast<double>();
            const Vec2d  along = (samples[neighbour(i, 1)].point.cast<double>() - start).normalized();
            const double reach = (end->reach(from.thickness, sharing.nominal_depth) - start).dot(along);
            size_t       count = 0;
            for (size_t k = 1; reach > 0. && k < n; ++k) {
                Sample      &sample   = samples[neighbour(i, k)];
                const double distance = (sample.point.cast<double>() - start).dot(along);
                if (! sample.room || sample.step || distance > reach + sharing.width.nominal)
                    break;
                if (sample.normal == Vec2d::Zero()) {
                    if (is_sharp(samples, neighbour(i, k))) {
                        sample.step = true;
                        // The sample at a corner belongs to the part before it.
                        count = forward ? k : k - 1;
                    }
                    break;
                }
                if (distance <= reach)
                    count = k;
            }
            for (size_t k = 1; k <= count; ++k) {
                samples[neighbour(i, k)].width = from.width;
                samples[neighbour(i, k)].room  = false;
            }
        }
    }
}

// Calls fn with the samples after or before one and their distance, up to a distance or to the end of the thin part or
// of the room beside it. Returns the sample behind that end and its distance, unless the width changes at a corner there.
template<class Fn> std::optional<std::pair<size_t, double>> walk(const Samples &samples, size_t i, bool forward, double reach, const Fn &fn)
{
    const size_t n = samples.size();
    double       distance = 0.;
    for (size_t j = i, k = 1; k < n; ++k) {
        // The sample at a corner belongs to the part before it.
        if (forward && samples[j].step)
            break;
        const size_t next = forward ? (j + 1) % n : (j + n - 1) % n;
        distance += step_length(samples, forward ? j : next);
        if (distance >= reach || (! forward && samples[next].step))
            break;
        if (samples[next].room != samples[i].room)
            return std::make_pair(next, distance);
        fn(samples[next], distance);
        j = next;
    }
    return std::nullopt;
}

// Spreads the steps between wall counts over a length, so that the walls bend instead of jumping. Next to room for
// infill the walls of a thin part keep their width, as a smaller one would open a gap between them.
void smooth_widths(Samples &samples, double reach)
{
    const size_t        n = samples.size();
    std::vector<double> smooth(n);
    for (size_t i = 0; i < n; ++i) {
        double sum = samples[i].width * reach, weight = reach;
        for (const bool forward : { false, true })
            walk(samples, i, forward, reach, [&sum, &weight, reach](const Sample &sample, double distance) {
                sum    += sample.width * (reach - distance);
                weight += reach - distance;
            });
        smooth[i] = sum / weight;
    }
    for (size_t i = 0; i < n; ++i)
        samples[i].width = smooth[i];
    for (size_t i = 0; i < n; ++i)
        if (samples[i].room)
            for (const bool forward : { false, true })
                if (const auto end = walk(samples, i, forward, reach, [](const Sample &, double) {}))
                    smooth[i] += (samples[end->first].width - smooth[i]) * (1. - end->second / reach);
    for (size_t i = 0; i < n; ++i)
        samples[i].width = smooth[i];
}

// The widths of a wall at the points of an ExPolygon, the contour first and then the holes. Before and after a point they
// differ only at a corner where the wall changes.
struct Widths
{
    std::vector<std::vector<float>> arriving, leaving;

    Widths() = default;
    Widths(const ExPolygon &centerline, float width)
    {
        for (const Polygon &contour : to_polygons(centerline))
            arriving.emplace_back(contour.size(), width);
        leaving = arriving;
    }

    void add_contour()
    {
        arriving.emplace_back();
        leaving.emplace_back();
    }
    void push_back(double before, double after)
    {
        arriving.back().push_back(float(before));
        leaving.back().push_back(float(after));
    }
    template<class Fn> Widths transformed(const Fn &fn) const
    {
        Widths out = *this;
        for (std::vector<std::vector<float>> *widths : { &out.arriving, &out.leaving })
            for (std::vector<float> &contour : *widths)
                std::transform(contour.begin(), contour.end(), contour.begin(), fn);
        return out;
    }
    Widths scaled(float factor) const { return transformed([factor](float width) { return width * factor; }); }
    Widths rounded() const
    {
        return transformed([](float width) { return float(std::max(coord_t(std::lround(width / double(width_step))), coord_t(1)) * width_step); });
    }
};

// The wall widths along the contours of an area.
class WidthField
{
public:
    // Contours of the area cut into steps, and the wall width at each of their points.
    ExPolygon area;
    Widths    widths;
    bool      joints_filled = false;

    // Returns nothing if all walls are nominal.
    static std::optional<WidthField> fit(const ExPolygon &area, const Sharing &sharing, bool allow_filling_joints)
    {
        const double                              nominal = sharing.width.nominal;
        const AABBTreeLines::LinesDistancer<Line> contours(to_lines(area));
        std::vector<Samples>                      all;
        bool                                      varies = false;
        for (size_t i = 0; i <= area.holes.size(); ++i) {
            Samples &samples = all.emplace_back(sample_contour((i == 0 ? area.contour : area.holes[i - 1]).points, 0.5 * nominal));
            for (Sample &sample : samples) {
                measure_thickness(sample, contours, sharing.room_from());
                varies |= sample.thickness != unknown && sample.thickness != open;
                // The walls would widen for a moment only.
                if (sample.thickness > sharing.widen_from && sample.thickness < sharing.widen_to && in_sharp_taper(sample))
                    sample.thickness = sharing.widen_to;
            }
            ignore_views(samples, sharing, contours);
            varies |= measure_necks(samples, sharing, contours);
        }
        if (! varies)
            return std::nullopt;

        WidthField out;
        for (Samples &samples : all) {
            const auto known = std::find_if(samples.begin(), samples.end(), [](const Sample &s) { return s.thickness != unknown; });
            // A corner continues the side before it.
            if (known != samples.end())
                std::rotate(samples.begin(), known, samples.end());
            int level = sharing.open_level();
            for (Sample &sample : samples) {
                if (sample.thickness != unknown)
                    level = sharing.level(sample.thickness);
                sample.level = level;
            }
            hold_levels(samples, sharing);
            merge_short_stretches(samples, sharing, 8. * nominal);
            for (size_t j = 0; j < samples.size(); ++j)
                out.m_lines.emplace_back(samples[j].point, samples[(j + 1) % samples.size()].point);
        }
        out.m_distancer = AABBTreeLines::LinesDistancer<Line>(out.m_lines);
        agree_across(all, sharing, out.m_distancer);

        std::vector<ThinEnd> thin_ends;
        for (Samples &samples : all) {
            if (std::all_of(samples.begin(), samples.end(), [](const Sample &s) { return s.thickness == unknown; })) {
                for (Sample &sample : samples)
                    sample.width = nominal;
            } else {
                for (Sample &sample : samples)
                    if (sample.thickness != unknown)
                        sample.width = sharing.wall_width(sample.thickness, sample.level);
                bridge_corners(samples, sharing.room_from(), 0.1 * nominal);
                append_thin_ends(samples, thin_ends);
            }
        }

        out.area.holes.resize(area.holes.size());
        for (size_t i = 0; i < all.size(); ++i) {
            Samples &samples = all[i];
            extend_thin_ends(samples, thin_ends, sharing);
            smooth_widths(samples, nominal);
            if (allow_filling_joints)
                out.joints_filled |= fill_joints(samples, sharing, contours);
            Points      &points = (i == 0 ? out.area.contour : out.area.holes[i - 1]).points;
            const size_t n      = samples.size();
            const auto   leaving = [&samples, n](size_t j) { return samples[j].step ? samples[(j + 1) % n].width : samples[j].width; };
            out.widths.add_contour();
            for (size_t j = 0; j < n; ++j) {
                const size_t next = (j + 1) % n;
                points.push_back(samples[j].point);
                out.widths.push_back(samples[j].width, leaving(j));
                out.m_line_widths.emplace_back(float(leaving(j)), float(samples[next].width));
                out.m_widest = std::max(out.m_widest, samples[j].width);
            }
        }
        return out;
    }

    // The widths of the wall with this centerline.
    Widths along(const ExPolygon &centerline) const
    {
        Widths out;
        for (const Polygon &contour : to_polygons(centerline)) {
            out.add_contour();
            const size_t n = contour.size();
            for (size_t i = 0; i < n; ++i) {
                const Point &prev  = contour.points[(i + n - 1) % n];
                const Point &point = contour.points[i];
                const Point &next  = contour.points[(i + 1) % n];
                const double width = nearest(point);
                if (left_normal(prev, point).dot(left_normal(point, next)) > facing_cos)
                    out.push_back(width, width);
                else
                    out.push_back(beside(point, prev, -1., width), beside(point, next, 1., width));
            }
        }
        return out;
    }

private:
    double width_on(size_t idx, double t) const
    {
        return m_line_widths[idx].first + std::clamp(t, 0., 1.) * (m_line_widths[idx].second - m_line_widths[idx].first);
    }

    double nearest(const Point &point) const
    {
        const size_t idx = std::get<1>(m_distancer.distance_from_lines_extra<false>(point));
        const Vec2d  v   = m_lines[idx].vector().cast<double>();
        return width_on(idx, (point - m_lines[idx].a).cast<double>().dot(v) / std::max(1., v.squaredNorm()));
    }

    // The width of an edge of the centerline next to its end, from the side of the area that it runs along. At a corner that is
    // not always the nearest side. Returns the width of the nearest one if there is no better match.
    double beside(const Point &end, const Point &other, double direction, double nearest_width) const
    {
        const Vec2d  edge   = (other - end).cast<double>();
        const double length = edge.norm();
        const Vec2d  point  = end.cast<double>() + edge * std::min(0.5, scaled<double>(0.05) / std::max(1., length));
        double       width  = nearest_width;
        double       least  = scaled<double>(0.03);
        for (const size_t idx : m_distancer.all_lines_in_radius(point.cast<coord_t>(), 1.5 * m_widest)) {
            const Vec2d  side        = m_lines[idx].vector().cast<double>();
            const double side_length = side.norm();
            if (direction * edge.dot(side) < 0.95 * length * side_length || side_length < 1.)
                continue;
            const Vec2d  to   = point - m_lines[idx].a.cast<double>();
            const double t    = to.dot(side) / (side_length * side_length);
            const double here = width_on(idx, t);
            // At a corner the wall may run on beyond the end of its side.
            const double beyond = side_length * std::max({ 0., -t, t - 1. });
            if (const double off = std::abs(cross2(side, to) / side_length - 0.5 * here) + 0.05 * beyond; off < least) {
                least = off;
                width = here;
            }
        }
        return std::abs(width - nearest_width) < scaled<double>(0.04) ? nearest_width : width;
    }

    Lines                                m_lines;
    std::vector<std::pair<float, float>> m_line_widths;
    double                               m_widest = 0.;
    AABBTreeLines::LinesDistancer<Line>  m_distancer;
};

// Drops points that nearly coincide and spikes without a width. Neither tells which side of the area an edge runs along.
void clean_contour(Points &points)
{
    const double tolerance2 = Slic3r::sqr(scaled<double>(0.002));
    const auto   needless   = [tolerance2](const Point &prev, const Point &point, const Point &next) {
        const Vec2d in = (point - prev).cast<double>(), on = (next - point).cast<double>();
        if (in.squaredNorm() < tolerance2)
            return true;
        const double off = cross2(in, on);
        return in.dot(on) < 0. && off * off < tolerance2 * std::max(in.squaredNorm(), on.squaredNorm());
    };
    for (size_t i = 0, kept = 0; points.size() > 2 && kept < points.size();) {
        const size_t n = points.size();
        i %= n;
        if (needless(points[(i + n - 1) % n], points[i], points[(i + 1) % n])) {
            points.erase(points.begin() + i);
            // The point before may have become the tip of a spike.
            i    = (i + n - 2) % (n - 1);
            kept = 0;
        } else {
            ++i;
            ++kept;
        }
    }
}

// Removes the parts of the centerlines where the walls of both sides do not fit next to each other.
ExPolygons without_narrow_loops(const ExPolygons &centerlines, float half_min)
{
    // A sharp corner cut short would grow past its end.
    ExPolygons out = intersection_ex(opening_ex(centerlines, half_min, jtMiter, corner_miter_limit), centerlines);
    for (ExPolygon &centerline : out)
        for (size_t i = 0; i < centerline.num_contours(); ++i)
            clean_contour(centerline.contour_or_hole(i).points);
    return out;
}

ExtrusionLine closed_wall(const Polygon &centerline, size_t depth, const std::vector<float> &arriving, const std::vector<float> &leaving)
{
    ExtrusionLine line(depth, false);
    line.is_closed = true;
    line.junctions.reserve(centerline.points.size() + 1);
    // Like Arachne's, contours run clockwise and holes counterclockwise.
    size_t start = 0;
    for (size_t i = centerline.points.size(); i-- > 0;) {
        const coord_t before = coord_t(arriving[i]), after = coord_t(leaving[i]);
        line.junctions.emplace_back(centerline.points[i], after, coord_t(depth));
        if (before != after) {
            start = line.junctions.size();
            line.junctions.emplace_back(centerline.points[i], before, coord_t(depth));
        }
    }
    // Between two widths, if there are any.
    std::rotate(line.junctions.begin(), line.junctions.begin() + start, line.junctions.end());
    if (start == 0)
        line.junctions.push_back(line.junctions.front());
    return line;
}

// Simplifies a wall without moving the corners where its width changes.
void simplify_wall(ExtrusionLine &wall, int64_t segment, int64_t deviation)
{
    const auto changes = [](const ExtrusionJunction &a, const ExtrusionJunction &b) { return a.p == b.p && a.w != b.w; };
    if (! changes(wall.junctions.back(), wall.junctions.front())) {
        wall.simplify(segment, deviation, Arachne::meshfix_maximum_extrusion_area_deviation());
        return;
    }
    std::vector<ExtrusionJunction> junctions;
    for (auto begin = wall.junctions.begin(); begin != wall.junctions.end();) {
        auto end = std::adjacent_find(begin, wall.junctions.end(), changes);
        if (end != wall.junctions.end())
            ++end;
        ExtrusionLine piece(wall.inset_idx, false);
        piece.junctions.assign(begin, end);
        piece.simplify(segment, deviation, Arachne::meshfix_maximum_extrusion_area_deviation());
        append(junctions, std::move(piece.junctions));
        begin = end;
    }
    // Clipping the wall against the layer below drops points that coincide. Lines this short are not extruded.
    for (size_t i = 1; i + 1 < junctions.size(); ++i)
        if (changes(junctions[i - 1], junctions[i]))
            junctions[i].p += ((junctions[i + 1].p - junctions[i].p).cast<double>().normalized() * (0.5 * SCALED_EPSILON)).cast<coord_t>();
    wall.junctions = std::move(junctions);
}

// A sharp corner between thin parts.
struct SharpCorner
{
    Point  point;
    // Into the material.
    Vec2d  middle;
    // Diameter of the circle between the corner and the other sides.
    double circle;
};

// The corners around which the walls turn by more than 96 degrees, with inner walls that have width to spare beside them.
std::vector<SharpCorner> find_sharp_corners(const ExPolygons &outline, const AkdWallsParams &params)
{
    std::vector<SharpCorner> out;
    if (params.wall_count < 2)
        return out;
    const double inner_from = 2. * std::max(double(params.outer.max), params.outer.min + 1.03 * params.inner.min + params.outer_wall_clearance);
    const double most       = 0.9 * 2. * (params.outer.nominal + params.outer_wall_clearance + (double(params.wall_count) - 1.) * params.inner.max);
    const double limit      = 1.1 * std::max(inner_from, most);
    for (const ExPolygon &area : outline) {
        std::optional<AABBTreeLines::LinesDistancer<Line>> contours;
        for (size_t c = 0; c < area.num_contours(); ++c) {
            const Points &points = area.contour_or_hole(c).points;
            for (size_t i = 0, n = points.size(); i < n; ++i) {
                const Point &before = points[(i + n - 1) % n], &corner = points[i], &after = points[(i + 1) % n];
                const Vec2d  in = left_normal(before, corner), on = left_normal(corner, after);
                if (const double cos = in.dot(on); cross2(in, on) >= 0. || cos > -0.1 || cos < -0.99)
                    continue;
                if (! contours)
                    contours.emplace(to_lines(area));
                const Vec2d  middle = (in + on).normalized();
                const double circle = inscribed_circle(corner, middle, *contours, limit).diameter;
                const auto   beside = [&](const Point &end, const Vec2d &normal) {
                    const Vec2d along = (end - corner).cast<double>();
                    return inscribed_circle(corner + (along * std::min(0.5, circle / along.norm())).cast<coord_t>(), normal, *contours, limit).diameter;
                };
                if (circle <= most && std::min(beside(before, in), beside(after, on)) >= inner_from)
                    out.push_back({ corner, middle, circle });
            }
        }
    }
    return out;
}

// Around a sharp corner the centerline of a wall runs out to a point that its round line does not reach. Two corners very
// close to each other in place of that one cut it flat. Expects the corners in the order of find_sharp_corners().
ExPolygons with_cut_corners(ExPolygons outline, const std::vector<SharpCorner> &corners)
{
    auto next = corners.begin();
    for (ExPolygon &area : outline)
        for (size_t c = 0; c < area.num_contours() && next != corners.end(); ++c) {
            Points points;
            for (const Point &point : area.contour_or_hole(c).points)
                if (next != corners.end() && next->point == point) {
                    const Point across = (Vec2d(next->middle.y(), -next->middle.x()) * scaled<double>(0.002)).cast<coord_t>();
                    points.push_back(point - across);
                    points.push_back(point + across);
                    ++next;
                } else
                    points.push_back(point);
            area.contour_or_hole(c).points = std::move(points);
        }
    return outline;
}

// Removes the corners with space left beside them. A cut there would only move the gap away from the corner.
void remove_open_corners(std::vector<SharpCorner> &corners, const AkdWalls &walls)
{
    ExPolygons open = walls.inner_area;
    append(open, walls.gaps);
    open = opening_ex(open, scaled<float>(0.04));
    corners.erase(std::remove_if(corners.begin(), corners.end(), [&open](const SharpCorner &corner) {
        const Point middle = corner.point + (corner.middle * (0.5 * corner.circle)).cast<coord_t>();
        return std::any_of(open.begin(), open.end(), [&](const ExPolygon &space) {
            return space.contains(middle) || (space.point_projection(middle) - middle).cast<double>().norm() < 0.5 * corner.circle; });
    }), corners.end());
}

void append_walls(const ExPolygon &centerline, size_t depth, const Widths &widths, VariableWidthLines &out)
{
    for (size_t i = 0; i <= centerline.holes.size(); ++i)
        out.emplace_back(closed_wall(i == 0 ? centerline.contour : centerline.holes[i - 1], depth, widths.arriving[i], widths.leaving[i]));
}

// The parts too wide for a single line, which get walls. Short changes between both are not worth it.
ExPolygons parts_with_loops(const ExPolygons &areas, const AkdWallsParams::Width &width)
{
    const auto length = [&width](const ExPolygon &part) { return part.area() / double(width.max); };
    ExPolygons out;
    for (const ExPolygon &area : areas) {
        ExPolygons wide = opening_ex({ area }, 0.5f * float(width.max), jtMiter, corner_miter_limit);
        // Where thin strokes meet they are a little wider.
        wide.erase(std::remove_if(wide.begin(), wide.end(), [&](const ExPolygon &part) {
            return part.area() < 0.5 * area.area() && length(part) < 8. * width.nominal && offset_ex(part, -0.5f * 1.35f * float(width.max)).empty();
        }), wide.end());
        if (wide.empty())
            continue;
        ExPolygons thin = diff_ex(ExPolygons{ area }, wide, ApplySafetyOffset::Yes);
        const size_t count = thin.size();
        thin.erase(std::remove_if(thin.begin(), thin.end(), [&](const ExPolygon &part) { return length(part) < 2. * width.nominal; }), thin.end());
        if (thin.empty())
            out.push_back(area);
        else if (thin.size() == count)
            append(out, std::move(wide));
        else
            append(out, diff_ex(ExPolygons{ area }, thin));
    }
    return out;
}

// A line along the longer side of the area, with the volume to fill it.
ThickPolyline straight_line(const ExPolygon &area)
{
    Lines sides = Geometry::convex_hull(area.contour.points).lines();
    const double angle = std::max_element(sides.begin(), sides.end(), [](const Line &a, const Line &b) { return a.length() < b.length(); })->orientation();
    ExPolygon flat = area;
    flat.rotate(-angle);
    const BoundingBox box = get_extents(flat);
    const coord_t     y   = box.center().y();
    ThickPolyline     line;
    line.points = { Point(box.min.x(), y).rotated(angle), Point(box.max.x(), y).rotated(angle) };
    line.width.assign(2, area.area() / box.size().x());
    return line;
}

// A line from a point beside the area through its middle, with the volume to fill it.
ThickPolyline line_from(const Point &start, const ExPolygon &area)
{
    const Vec2d along = (area.contour.centroid() - start).cast<double>().normalized();
    double      from  = std::numeric_limits<double>::max(), to = 0.;
    for (const Point &point : area.contour.points) {
        const double distance = (point - start).cast<double>().dot(along);
        from = std::min(from, distance);
        to   = std::max(to, distance);
    }
    ThickPolyline out;
    out.points = { start, start + (along * to).cast<coord_t>() };
    out.width.assign(2, area.area() / (to - from));
    return out;
}

// The same from the nearest of the lines beside the area.
ThickPolyline joined_line(const ExPolygon &area, const ThickPolyline *begin, const ThickPolyline *end)
{
    const Point middle = area.contour.centroid();
    Point       start  = begin->first_point();
    for (const ThickPolyline *line = begin; line != end; ++line)
        for (const ThickLine &part : line->thicklines())
            if (const Point point = middle.projection_onto(part); (point - middle).cast<double>().squaredNorm() < (start - middle).cast<double>().squaredNorm())
                start = point;
    return line_from(start, area);
}

Point middle_of(Polyline line)
{
    line.clip_end(0.5 * line.length());
    return line.last_point();
}

// A line for an area too small for a medial axis, from the walls beside it if there are any.
ThickPolyline small_line(const ExPolygon &area, const Polylines &seams)
{
    if (! seams.empty())
        if (ThickPolyline line = line_from(middle_of(seams.front()), area); line.length() > seams.front().length())
            return line;
    return straight_line(area);
}

// The stretches of the contour of a thin part where it borders the walls of a wider one.
Polylines seams_with_walls(const ExPolygon &gap, const AABBTreeLines::LinesDistancer<Line> &walls, const AABBTreeLines::LinesDistancer<Line> &outline)
{
    Polylines out;
    for (const Polygon &contour : to_polygons(gap)) {
        const Lines       lines = contour.lines();
        const size_t      n     = lines.size();
        std::vector<char> seam;
        for (const Line &line : lines) {
            const Point middle = line.midpoint();
            seam.push_back(walls.distance_from_lines<false>(middle) < scaled<double>(0.02) && outline.distance_from_lines<false>(middle) > scaled<double>(0.02));
        }
        const size_t first = std::find(seam.begin(), seam.end(), 0) - seam.begin();
        if (first == n)
            continue;
        for (size_t k = 1; k < n; ++k)
            if (const size_t i = (first + k) % n; seam[i]) {
                if (! seam[(i + n - 1) % n])
                    out.emplace_back(Points{ lines[i].a });
                out.back().points.push_back(lines[i].b);
            }
    }
    return out;
}

// Whether a thin part is only the short end of a sharp tip, narrowing from the walls to a point.
bool is_tip_end(const ExPolygon &gap, const Polylines &seams, double max_length)
{
    if (seams.size() != 1 || ! gap.holes.empty())
        return false;
    const Point base   = middle_of(seams.front());
    double      length = 0.;
    for (const Point &point : gap.contour.points)
        length = std::max(length, (point - base).cast<double>().norm());
    return length < max_length && gap.area() < 0.7 * length * seams.front().length();
}

// Polyline::clip_end() leaves the widths of the points it removes.
void shorten(ThickPolyline &line, double distance)
{
    line.clip_end(distance);
    line.width.resize(2 * line.points.size() - 2);
}

// Next to a seam the medial axis bends into a corner. Leads the end of the line to the seam instead.
void lead_to_seam(ThickPolyline &line, const Polylines &seams, double max_width)
{
    const Point     end     = line.last_point();
    double          nearest = max_width;
    const Polyline *seam    = nullptr;
    for (const Polyline &candidate : seams)
        // The axis forks half the length of the seam before it.
        if (const double distance = (end.projection_onto(candidate) - end).cast<double>().norm(); distance < std::min(nearest, 0.6 * candidate.length())) {
            nearest = distance;
            seam    = &candidate;
        }
    if (seam == nullptr)
        return;
    const double width = std::min(seam->length(), *std::max_element(line.width.begin(), line.width.end()));
    shorten(line, std::clamp(0.75 * width - nearest, 0., 0.45 * line.length()));
    const Point target = seam->length() < 1.5 * max_width ? middle_of(*seam) : line.last_point().projection_onto(*seam);
    if (target == line.last_point())
        return;
    const coordf_t last_width = line.width.back();
    line.points.push_back(target);
    line.width.insert(line.width.end(), 2, last_width);
}

// Lines through the middle of the parts too thin for a wall on each side.
void append_thin_walls(const ExPolygons &gaps, const ExPolygons &outline, const ExPolygons &walls, const AkdWallsParams &params, VariableWidthLines &out)
{
    const AABBTreeLines::LinesDistancer<Line> contours(to_lines(outline));
    const AABBTreeLines::LinesDistancer<Line> wall_contours(to_lines(walls));
    const float    half_min = 0.5f * float(params.outer.min);
    ThickPolylines    middles;
    std::vector<char> whole;
    const auto shared = [&middles](const Point &end) {
        return std::count_if(middles.begin(), middles.end(), [&end](const ThickPolyline &middle) { return middle.first_point() == end || middle.last_point() == end; }) > 1;
    };
    for (const ExPolygon &gap : opening_ex(gaps, 0.5f * float(params.min_feature))) {
        const size_t found = middles.size();
        // Too small to shorten its line.
        bool         small = false;
        const Polylines seams = walls.empty() ? Polylines() : seams_with_walls(gap, wall_contours, contours);
        if (is_tip_end(gap, seams, 2.5 * params.outer.nominal))
            continue;
        gap.medial_axis(params.min_feature, 1.5 * params.outer.max, &middles);
        for (size_t i = found; i < middles.size() && ! seams.empty(); ++i)
            for (int side = 0; side < 2; ++side) {
                if (! shared(middles[i].last_point()))
                    lead_to_seam(middles[i], seams, params.outer.max);
                middles[i].reverse();
            }
        // The medial axis drops short lines, but a neck, the tip of a spike or a short stroke still needs one.
        Polygons covered;
        for (size_t i = found; i < middles.size(); ++i)
            for (const ThickLine &line : middles[i].thicklines())
                append(covered, offset(Polyline(line.a, line.b), 0.5f * float(std::max(line.a_width, line.b_width)) + float(SCALED_EPSILON)));
        const size_t lines = middles.size();
        // A corner beside a line needs none.
        const float half_rest = covered.empty() ? half_min : std::max(half_min, 0.35f * float(params.outer.nominal));
        for (const ExPolygon &rest : covered.empty() ? ExPolygons{ gap } : opening_ex(diff_ex(ExPolygons{ gap }, covered), half_rest))
            if (! offset_ex(rest, -half_rest).empty()) {
                small = covered.empty();
                middles.emplace_back(small ? small_line(rest, seams) : joined_line(rest, middles.data() + found, middles.data() + lines));
            }
        whole.resize(middles.size(), small);
    }
    if (middles.empty())
        return;

    // A line is as long as its round ends reach, so it stops half its width before the end of the part.
    std::vector<std::pair<bool, bool>> ends_free;
    for (size_t i = 0; i < middles.size(); ++i) {
        const ThickPolyline &middle = middles[i];
        const auto ends_at_contour = [&](const Point &end) { return ! whole[i] && ! shared(end) && contours.distance_from_lines<false>(end) < scaled<double>(0.02); };
        ends_free.emplace_back(ends_at_contour(middle.first_point()), ends_at_contour(middle.last_point()));
    }
    for (size_t i = 0; i < middles.size(); ++i) {
        ThickPolyline &middle = middles[i];
        const double   most   = 0.3 * middle.length();
        for (const bool free : { ends_free[i].second, ends_free[i].first }) {
            if (free)
                shorten(middle, std::min(most, 0.5 * *std::max_element(middle.width.begin(), middle.width.end())));
            middle.reverse();
        }
        ExtrusionLine &line = out.emplace_back(0, true);
        for (size_t j = 0; j < middle.points.size(); ++j)
            line.junctions.emplace_back(middle.points[j], std::clamp(coord_t(middle.width[j == 0 ? 0 : 2 * j - 1]), params.outer.min, params.outer.max), 0);
    }
}

AkdWalls generate_walls(const ExPolygons &outline, const AkdWallsParams &params)
{
    AkdWalls out;
    out.inner_area = outline;
    double view_length = 0.;
    for (size_t depth = 0; depth < params.wall_count && ! out.inner_area.empty(); ++depth) {
        const bool   outer = depth == 0;
        const int    left  = int(params.wall_count + params.later_walls - depth);
        Sharing      sharing{ outer ? params.outer : params.inner, left, 0., 0. };
        const AkdWallsParams::Width &width = sharing.width;
        if (outer && left > 1) {
            // The inner walls take up the difference wherever they fit.
            sharing.loops        = 1;
            // A little more than the minimum, as rounding must not remove these walls.
            const double inner_min = 1.03 * params.inner.min + params.outer_wall_clearance;
            sharing.nominal_from = 2. * (width.nominal + inner_min);
            sharing.open_from    = std::max(2. * width.max, 2. * (width.min + inner_min));
            // A little less than the maximum, as rounding must not make these walls give up.
            const double inner_loops = left - 1;
            const double inner_max   = std::max(0.98 * params.inner.max, double(params.inner.nominal));
            sharing.nominal_depth    = width.nominal + params.outer_wall_clearance + inner_loops * params.inner.nominal;
            sharing.widen_from = 2. * (width.nominal + params.outer_wall_clearance + inner_loops * inner_max);
            sharing.widen_to   = std::min(2. * sharing.nominal_depth + params.max_gap, sharing.widen_from + 2. * (width.max - width.nominal));
            if (sharing.widen_to <= sharing.widen_from)
                sharing.widen_to = 0.;
        } else {
            sharing.nominal_depth = double(left) * width.nominal;
            sharing.open_from = sharing.nominal_from = 2. * sharing.nominal_depth + std::min(double(std::max(params.narrow_infill, params.max_gap)), 2. * left * ((1. + max_open_share) * width.max - width.nominal));
        }

        if (outer)
            view_length = 1.5 * sharing.room_from();
        sharing.view_length = view_length;

        const float        half_nominal = 0.5f * float(width.nominal);
        // Two walls closer than this do not fit side by side.
        const float        half_min     = 0.5f * float(width.min) - float(SCALED_EPSILON);
        const ExPolygons   areas        = std::move(out.inner_area);
        const ExPolygons   walled       = outer ? parts_with_loops(areas, width) : areas;
        VariableWidthLines lines;
        ExPolygons         covered, inside;
        for (const ExPolygon &area : walled) {
            if (std::optional<WidthField> field = WidthField::fit(area, sharing, true); ! field) {
                ExPolygons centerlines = without_narrow_loops(offset_ex(area, -half_nominal), half_min);
                append(covered, offset_ex(centerlines, half_nominal + ClipperSafetyOffset, jtMiter, corner_miter_limit));
                append(inside, offset_ex(centerlines, -half_nominal));
                for (const ExPolygon &centerline : centerlines)
                    append_walls(centerline, depth, Widths(centerline, float(width.nominal)), lines);
            } else {
                const auto centerlines_of = [half_min](const WidthField &field) {
                    const Widths offsets = field.widths.scaled(-0.5f);
                    return without_narrow_loops(variable_offset_inner_ex(field.area, offsets.arriving, DefaultMiterLimit, &offsets.leaving), half_min);
                };
                ExPolygons centerlines = centerlines_of(*field);
                if (field->joints_filled) {
                    // Wider walls may leave no room for a loop in the narrowest part of a joint, which would split it.
                    std::optional<WidthField> plain = WidthField::fit(area, sharing, false);
                    if (ExPolygons fewer = centerlines_of(*plain); number_polygons(fewer) < number_polygons(centerlines)) {
                        centerlines = std::move(fewer);
                        field       = std::move(plain);
                    }
                }
                VariableWidthLines walls;
                for (const ExPolygon &centerline : centerlines) {
                    const Widths widths = field->along(centerline);
                    const Widths outwards = widths.scaled(0.5f), inwards = widths.scaled(-0.5f);
                    append(covered, offset_ex(variable_offset_outer_ex(centerline, outwards.arriving, corner_miter_limit, &outwards.leaving), ClipperSafetyOffset));
                    append(inside, variable_offset_inner_ex(centerline, inwards.arriving, DefaultMiterLimit, &inwards.leaving));
                    append_walls(centerline, depth, widths.rounded(), walls);
                }
                const int64_t deviation = int64_t(params.tolerance) * int64_t(params.tolerance);
                const int64_t segment   = int64_t(width.nominal) * int64_t(width.nominal);
                for (ExtrusionLine &wall : walls)
                    simplify_wall(wall, segment, deviation);
                append(lines, std::move(walls));
            }
        }
        ExPolygons gaps = diff_ex(areas, covered);
        if (outer)
            append_thin_walls(gaps, areas, covered, params, lines);
        else
            append(out.gaps, std::move(gaps));
        // Walls that meet leave slivers between them.
        const float sliver = 0.05f * float(width.nominal);
        out.inner_area = offset2_ex(inside, -sliver - float(outer ? params.outer_wall_clearance : 0), sliver);
        if (! lines.empty())
            out.walls.emplace_back(std::move(lines));
    }
    return out;
}

} // namespace

AkdWalls generate_akd_walls(const ExPolygons &outline, const AkdWallsParams &params)
{
    std::vector<SharpCorner> corners = find_sharp_corners(outline, params);
    if (corners.empty())
        return generate_walls(outline, params);
    AkdWalls     out   = generate_walls(with_cut_corners(outline, corners), params);
    const size_t tried = corners.size();
    remove_open_corners(corners, out);
    if (corners.size() < tried)
        out = generate_walls(with_cut_corners(outline, corners), params);
    return out;
}

} // namespace Slic3r
