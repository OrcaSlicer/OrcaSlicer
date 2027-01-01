#include "TangoWalls.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

#include <Eigen/Geometry>

#include "AABBTreeLines.hpp"
#include "Arachne/WallToolPaths.hpp"
#include "Arachne/utils/ExtrusionJunction.hpp"
#include "Arachne/utils/ExtrusionLine.hpp"
#include "BoundingBox.hpp"
#include "ClipperUtils.hpp"
#include "ExPolygon.hpp"
#include "Geometry/ConvexHull.hpp"
#include "Geometry/MedialAxis.hpp"
#include "Line.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "Polyline.hpp"
#include "PrintConfig.hpp"
#include "libslic3r.h"

namespace Slic3r {

using Arachne::ExtrusionJunction;
using Arachne::ExtrusionLine;
using Arachne::VariableWidthLines;

namespace {

// Two sides share the space between them up to this angle (30 degrees). A wider wedge is a corner, where the walls turn.
constexpr double facing_cos = 0.86603;
// A side facing a point ends where the circle between them touches its end this far from square (20 degrees).
constexpr double end_cos    = 0.93969;
// Consecutive edges count as one curve up to this angle (30 degrees).
constexpr double curve_cos  = 0.86603;
// Keeps corners sharp down to that angle where walls too close to each other are removed.
constexpr double corner_miter_limit = 6.;
// Walls hold where a part gets this much thicker than they fill, so that noise in the thickness does not change their count.
constexpr double hold_margin = 1.02;
// Walls of the maximum width that fill all but this share of a part leave the rest open, as a line there would make them narrow.
constexpr double max_open_share = 0.05;
// Walls close a pocket if wider ones fill at least this share of it.
constexpr double min_closed_share = 0.5;
// A circle this much wider than what the walls can close only fits beside real room. At a T junction it is a quarter wider at most.
constexpr double min_room = 1.25;
// At most so many walls share what does not fit, as measuring for hundreds of them takes long. More are nominal up to there.
constexpr size_t max_sharing_walls = 10;
// Two inner walls closer than this share of their width would print over each other, so they join there.
constexpr double pinch_share = 0.5;
// The other ends stop this share of the width beside the joined line, which their round ends reach.
constexpr double beside_share = 0.7;
// A step to the side is at most this share of the line width long. A spike is twice that at most, there and back.
constexpr double step_share = 0.6;
// A slant in place of a step begins and ends this share of the line width away from it.
constexpr double slant_share = 0.5;
// An outer wall keeps its width between two thin parts for at most so many line widths.
constexpr double max_hold = 20.;
// It does so where the inner walls get at least this share of their minimum. Where it is less than that, they end a little earlier.
constexpr double hold_share = 0.7;
// Where they do not get that, as beside the corners of a rib, they may leave open what a square of this many line widths covers.
constexpr double hold_open = 1.;
// Inner walls start at a thickness smaller by this share where the part is about as thick as they need.
constexpr double early_share = 0.07;
constexpr double about_as_thick = 0.05;
// A loop runs on through a short strip where its two sides are at least this share of the minimum width apart, as a loop of its own would fill it.
constexpr double narrow_share = 0.6;
// An outer wall keeps its width in a joint where the gap is smaller than this share of a square line width.
constexpr double open_joint = 0.2;
// Widths are rounded to this, so that noise does not split a wall into many short paths.
coord_t          width_step() { return scaled<coord_t>(0.005); }

constexpr double unknown = -1.;
constexpr double open    = std::numeric_limits<double>::infinity();

// How the space across a part is shared by the walls of both of its sides.
struct Sharing
{
    TangoWallsParams::Width width;
    // The walls each side may still get.
    int    loops;
    // From this thickness on something else fills the middle.
    double open_from;
    // From this thickness on the walls are nominal.
    double nominal_from;
    // Between these thicknesses the walls widen by what the next ones cannot fill.
    double widen_from = 0.;
    double widen_to   = 0.;
    // Where the next walls do not fit yet, from the first thickness on, a line of gap fill at least this wide does. Up to the second it could.
    double line_from = 0.;
    double line_to   = 0.;
    double line      = 0.;
    // What this wall and all the next ones take of one side when nominal.
    double nominal_depth = 0.;
    // The widest walls close a pocket up to this thickness, if it is smaller than the area.
    double pocket_to       = 0.;
    double max_pocket_area = 0.;
    // The walls do not widen in a joint for a gap smaller than this.
    double max_open_joint  = 0.;
    // A shorter side with room for infill between thin parts is the view along another part, as at a bend or a junction.
    double view_length   = 0.;
    TangoWallCount wall_count_preference = TangoWallCount::Fewest;
    // Whether these walls keep their width where the thickness changes for a short way.
    bool steady = false;

    // With a level for the line of gap fill between both.
    int  open_level() const { return loops + (line > 0. ? 2 : 1); }
    bool is_line(int level) const { return level > loops && level < open_level(); }

    // The thickness from which on the walls have a level.
    double from(int level) const
    {
        if (level > loops)
            return level == open_level() ? open_from : line_from;
        const double filled = 2. * (level - 1) * width.max;
        if (wall_count_preference == TangoWallCount::Fewest)
            return filled;
        // From here on they are closer to nominal than with one wall less.
        const double closest = 4. * width.nominal * level * (level - 1) / (2. * level - 1.);
        return std::min(filled, wall_count_preference == TangoWallCount::Most ? least(level) : std::max(closest, least(level)));
    }

    // From this thickness on that many walls fit. Away from the minimum, where smoothing would leave a wall too narrow to stay.
    double least(int level) const { return level == 1 ? 0. : 2. * level * std::min(1.15 * width.min, double(width.nominal)); }

    // From this thickness on there is room beside the walls whatever their width.
    double room_from() const { return std::max({ open_from, nominal_from, widen_to }); }

    // Lets the walls widen up to pocket_to. Other parts of that thickness must have been measured as open.
    void close_pockets()
    {
        if (widen_from > 0.)
            widen_to = pocket_to;
        else
            open_from = nominal_from = pocket_to;
    }

    // The walls of each side at a thickness, or open_level().
    int level(double thickness) const
    {
        if (thickness >= open_from)
            return open_level();
        if (line > 0. && thickness >= line_from)
            return loops + 1;
        int count = 1;
        while (count < loops && thickness > from(count + 1) + SCALED_EPSILON)
            ++count;
        return count > 1 && thickness < 2. * count * width.min ? count - 1 : count;
    }

    bool fits(double thickness, int level) const
    {
        if (level > loops)
            return thickness >= from(level);
        return thickness <= 2. * level * width.max && thickness >= least(level);
    }

    // Walls of the minimum width that overlap are removed by the caller.
    double wall_width(double thickness, int level) const
    {
        // A little less room than for two of the next walls, as these would fit in places only.
        if (is_line(level))
            return std::clamp(0.5 * (thickness - line), double(width.min), std::max(double(width.nominal), width.min + 0.05 * line));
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
    // Between two points of the contour.
    bool   cut       = false;
    double thickness = unknown;
    // Where the circle that measures the thickness touches the facing side.
    Point  facing;
    int    level     = 0;
    // There is more room beside it than at a bend or a junction of parts this thick.
    double room_over = 0.;
    // Whether the level is that of the facing side.
    bool   agreed    = false;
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
            out.push_back({here + (edge * (double(cut) / cuts)).cast<coord_t>(), on, true});
    }
    return out;
}

// Sets the thickness to the diameter of the circle that touches the sample and a side facing it. Next to a corner it stays unknown.
void measure_thickness(Sample &sample, const AABBTreeLines::LinesDistancer<Line> &contours, double max_thickness)
{
    if (sample.normal == Vec2d::Zero())
        return;
    const Vec2d  p          = sample.point.cast<double>();
    const Vec2d &n          = sample.normal;
    const double max_radius = 0.5 * max_thickness;
    double       radius     = max_radius;
    // How far its centre is from the line of the facing side, less than the radius beyond the end of it.
    double       off_line   = max_radius;
    const std::vector<size_t> nearby = contours.all_lines_in_radius((p + n * max_radius).cast<coord_t>(), max_radius);
    for (const size_t idx : nearby) {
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
        double       off   = r;
        const Vec2d  touch = p + n * r - facing * r;
        const double t     = (touch - a).dot(b - a) / (b - a).squaredNorm();
        if (t < 0. || t > 1.) {
            const Vec2d  to_end = (t < 0. ? a : b) - p;
            const double ahead  = to_end.dot(n);
            if (ahead <= 0.)
                continue;
            r   = to_end.squaredNorm() / (2. * ahead);
            off = (n * r - to_end).dot(facing);
        }
        // Both sides of a corner give the same circle.
        if (r < radius || (r == radius && off > off_line)) {
            radius        = r;
            off_line      = off;
            sample.facing = (p + (n - facing) * r).cast<coord_t>();
        }
    }
    // On a curve the next edge goes on from there, at a bend the side ends.
    if (off_line < end_cos * radius)
        return;
    // The circle may cross a side that does not face the sample. Near its centre that is a corner.
    const Point  centre    = (p + n * radius).cast<coord_t>();
    const double clearance = radius * (radius < max_radius ? 0.5 : 0.95);
    if (std::all_of(nearby.begin(), nearby.end(), [&](size_t idx) { return contours.get_line(idx).distance_to_squared(centre) > clearance * clearance; }))
        sample.thickness = radius < max_radius ? 2. * radius : open;
}

// The diameter of the largest circle inside the contours that touches them at a point, whatever else it touches.
double inscribed_circle(const Point &point, const Vec2d &normal, const AABBTreeLines::LinesDistancer<Line> &contours, double max_diameter)
{
    const Vec2d p   = point.cast<double>();
    double      out = max_diameter;
    for (const size_t idx : contours.all_lines_in_radius((p + normal * (0.5 * max_diameter)).cast<coord_t>(), 0.5 * max_diameter)) {
        const Line  &line   = contours.get_line(idx);
        const Vec2d  a      = line.a.cast<double>() - p, b = line.b.cast<double>() - p;
        const Vec2d  facing = left_normal(line.a, line.b);
        // The circle touches the line itself or one of its ends.
        if (const double turn = 1. - normal.dot(facing), distance = -a.dot(facing); turn > EPSILON && distance > SCALED_EPSILON) {
            const Vec2d touch = (normal - facing) * (distance / turn);
            if (const double t = (touch - a).dot(b - a); t >= 0. && t <= (b - a).squaredNorm())
                out = std::min(out, 2. * distance / turn);
        }
        for (const Vec2d &end : { a, b })
            if (const double ahead = end.dot(normal); ahead > SCALED_EPSILON)
                out = std::min(out, end.squaredNorm() / ahead);
    }
    return out;
}

double step_length(const Samples &samples, size_t i)
{
    return (samples[(i + 1) % samples.size()].point - samples[i].point).cast<double>().norm();
}

// Whether the contour turns by more than 40 degrees at a corner. Lines of different widths cross far from a flatter one.
bool is_sharp(const Samples &samples, size_t i)
{
    if (samples[i].normal != Vec2d::Zero())
        return false;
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

// Measures the sides of pockets with room for infill that are too small for it, if wider walls close them. Returns whether there are any.
bool measure_pockets(std::vector<Samples> &all, const Sharing &sharing, const ExPolygon &area, const AABBTreeLines::LinesDistancer<Line> &contours)
{
    const float              room = 0.5f * float(sharing.room_from()), widest = 0.5f * float(sharing.pocket_to);
    bool                     found = false;
    std::vector<BoundingBox> extents;
    for (size_t contour = 0; contour < all.size(); ++contour)
        extents.push_back(get_extents(area.contour_or_hole(contour)));
    // The middles of the parts that the walls do not close.
    for (const ExPolygon &middle : offset_ex(area, -room)) {
        if (middle.area() > sharing.max_pocket_area || ! offset_ex(middle, room - widest).empty())
            continue;
        const double pocket_area = Slic3r::area(offset_ex(middle, room - float(sharing.nominal_depth)));
        if (pocket_area > sharing.max_pocket_area)
            continue;
        const ExPolygons                         pocket = offset_ex(middle, room);
        const BoundingBox                        bounds = get_extents(pocket).inflated(sharing.width.nominal);
        std::vector<std::pair<Sample *, Sample>> sides;
        double                                   closed = 0.;
        for (size_t contour = 0; contour < all.size(); ++contour) {
            if (! extents[contour].overlap(bounds))
                continue;
            Samples &samples = all[contour];
            for (size_t i = 0; i < samples.size(); ++i) {
                if (samples[i].thickness != open || ! bounds.contains(samples[i].point))
                    continue;
                Sample side = samples[i];
                measure_thickness(side, contours, sharing.pocket_to);
                if (side.thickness == unknown || side.thickness == open)
                    continue;
                const Point centre = (side.point.cast<double>() + side.normal * (0.5 * side.thickness)).cast<coord_t>();
                if (std::any_of(pocket.begin(), pocket.end(), [&centre](const ExPolygon &part) { return part.contains(centre); })) {
                    closed += step_length(samples, i) * (0.5 * side.thickness - sharing.nominal_depth);
                    sides.emplace_back(&samples[i], side);
                }
            }
        }
        // The walls do not reach into a corner of a pocket.
        if (closed < min_closed_share * pocket_area)
            continue;
        for (const auto &[sample, side] : sides)
            *sample = side;
        found |= ! sides.empty();
    }
    return found;
}

// Marks the samples beside real room, where the walls have nothing to close.
void find_rooms(std::vector<Samples> &all, const Sharing &sharing, const ExPolygon &area)
{
    // What all the walls can close, and what the outer ones can without inner walls or a line of gap fill.
    for (const double thickness : { sharing.room_from(), sharing.open_from }) {
        const double     radius  = 0.5 * min_room * thickness;
        const ExPolygons middles = offset_ex(area, -float(radius));
        if (! middles.empty()) {
            const AABBTreeLines::LinesDistancer<Line> lines(to_lines(middles));
            for (Samples &samples : all)
                for (Sample &sample : samples)
                    if (sample.room_over == 0. && lines.distance_from_lines<false>(sample.point) < radius + 0.1 * sharing.width.nominal)
                        sample.room_over = thickness;
        }
        if (sharing.open_from == sharing.room_from() || sharing.line > 0.)
            return;
    }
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
        double       longest = 0., length = 0., facing = 0.;
        size_t       count   = 1;
        const double closed  = samples[i].thickness < sharing.open_from ? sharing.open_from : sharing.room_from();
        for (; count < n && longest < sharing.view_length && facing < sharing.width.nominal && ! thin(i + count) && samples[(i + count) % n].room_over < closed; ++count) {
            const size_t at = (i + count) % n;
            length += step_length(samples, (at + n - 1) % n);
            longest = std::max(longest, length);
            if (is_sharp(samples, at))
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

// Forgets the thickness of a few samples that only see the end of a corner across a small part, where the circle does not fit between its sides.
void ignore_far_corners(Samples &samples, double min_length, const AABBTreeLines::LinesDistancer<Line> &contours)
{
    const size_t n     = samples.size();
    const auto   known = [&samples, n](size_t i) { return samples[i % n].thickness != unknown; };
    for (size_t i = 0; i < n; ++i) {
        if (known(i) || ! known(i + 1))
            continue;
        size_t count  = 1;
        double length = 0.;
        bool   far    = true;
        for (; far && known(i + count); ++count) {
            const Sample &sample = samples[(i + count) % n];
            length += step_length(samples, (i + count) % n);
            far     = length < min_length && sample.thickness != open &&
                      inscribed_circle(sample.point, sample.normal, contours, sample.thickness) < 0.92 * sample.thickness;
        }
        // Without any other thickness the walls would be nominal.
        if (far && std::count_if(samples.begin(), samples.end(), [](const Sample &sample) { return sample.thickness != unknown; }) > std::ptrdiff_t(count - 1))
            for (size_t k = 1; k < count; ++k)
                samples[(i + k) % n].thickness = unknown;
    }
}

// Samples with the same wall count next to each other.
struct Stretch
{
    size_t begin, count;
    double length;
    bool   agreed, roomy;
};

std::vector<Stretch> find_stretches(const Samples &samples)
{
    const size_t n     = samples.size();
    size_t       first = 0;
    while (first < n && samples[first].level == samples[(first + n - 1) % n].level)
        ++first;
    std::vector<Stretch> stretches;
    for (size_t k = 0; k < n; ++k) {
        const size_t i = (first + k) % n;
        if (k == 0 || samples[i].level != samples[(i + n - 1) % n].level)
            stretches.push_back({i, 0, 0., false, false});
        ++stretches.back().count;
        stretches.back().length += step_length(samples, i);
        stretches.back().agreed |= samples[i].agreed;
        stretches.back().roomy  |= samples[i].room_over > 0.;
    }
    return stretches;
}

// Lets a knob at the end of a thin part keep the walls of that part, where a loop of its own would be tiny.
void close_knobs(Samples &samples, const Sharing &sharing)
{
    const size_t               n         = samples.size();
    const std::vector<Stretch> stretches = find_stretches(samples);
    for (size_t s = 0; stretches.size() > 1 && s < stretches.size(); ++s) {
        const Stretch &stretch = stretches[s];
        const int      level   = samples[(stretch.begin + n - 1) % n].level;
        if (samples[stretch.begin].level != sharing.open_level() || stretch.roomy || level > sharing.loops ||
            level != samples[(stretch.begin + stretch.count) % n].level)
            continue;
        const auto at = [&samples, &stretch, n](size_t k) -> Sample & { return samples[(stretch.begin + k) % n]; };
        // The last samples without a thickness are beside the thin part again.
        size_t     last = stretch.count - 1;
        while (last > 0 && at(last).thickness == unknown)
            --last;
        double     length = 0., turn = 0.;
        Vec2d      normal = at(0).normal;
        for (size_t k = 1; k <= last; ++k) {
            length += step_length(samples, (stretch.begin + k - 1) % n);
            if (const Vec2d &next = at(k).normal; next != Vec2d::Zero()) {
                turn  += std::atan2(cross2(normal, next), normal.dot(next));
                normal = next;
            }
        }
        // The outline turns around a knob. In a longer one the walls would leave a gap.
        if (length > 3.5 * sharing.open_from || turn < PI / 4.)
            continue;
        for (size_t k = 0; k < stretch.count; ++k) {
            at(k).level     = level;
            at(k).thickness = unknown;
        }
    }
}

// Turns a stretch of another wall count too short to be worth the change into the count beside it. Returns whether there was one.
bool merge_short_stretch(Samples &samples, const Sharing &sharing, double min_length)
{
    const size_t               n         = samples.size();
    const std::vector<Stretch> stretches = find_stretches(samples);
    if (stretches.size() < 2)
        return false;
    const auto is_open = [&samples, &sharing](const Stretch &stretch) { return samples[stretch.begin].level > sharing.loops; };
    const auto stays   = [&samples, &sharing](const Stretch &stretch) {
        return stretch.agreed || (stretch.roomy && samples[stretch.begin].level == sharing.open_level()); };
    std::vector<size_t> order;
    for (size_t s = 0; s < stretches.size(); ++s)
        if (! stays(stretches[s]) && stretches[s].length < (is_open(stretches[s]) ? std::min(min_length, 1.5 * sharing.open_from) : min_length))
            order.push_back(s);
    std::stable_sort(order.begin(), order.end(), [&stretches](size_t a, size_t b) { return stretches[a].length < stretches[b].length; });
    for (const size_t s : order) {
        const Stretch &stretch = stretches[s];
        const Stretch *longer  = &stretches[(s + stretches.size() - 1) % stretches.size()], *shorter = &stretches[(s + 1) % stretches.size()];
        if (shorter->length >= longer->length)
            std::swap(longer, shorter);
        for (const Stretch *beside : { longer, shorter }) {
            const int level = samples[beside->begin].level;
            // The view along another part of the outline, as at a bend or a junction, is no room for infill.
            const bool junction = is_open(stretch) && level < samples[stretch.begin].level;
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
                if (junction && sample.thickness >= sharing.open_from)
                    sample.thickness = unknown;
            }
            return true;
        }
    }
    return false;
}

// Merging can leave facing sides with different wall counts. Both then take the count of the thickness between them.
// A line of gap fill needs both sides. Where one has given it up, it comes back if the other has a long stretch of it, or else both widen.
void agree_across(std::vector<Samples> &all, const Sharing &sharing, double min_line)
{
    struct Side { int level; double length; };
    Lines                                    lines;
    std::vector<Side>                        sides;
    std::vector<std::pair<Sample *, size_t>> merged;
    for (Samples &samples : all) {
        const size_t first = sides.size(), n = samples.size();
        sides.resize(first + n);
        for (const Stretch &stretch : find_stretches(samples))
            for (size_t k = 0; k < stretch.count; ++k)
                sides[first + (stretch.begin + k) % n] = { samples[stretch.begin].level, stretch.length };
        for (size_t i = 0; i < n; ++i) {
            lines.emplace_back(samples[i].point, samples[(i + 1) % n].point);
            if (const double thickness = samples[i].thickness; thickness != unknown && thickness != open)
                if (const int level = sharing.level(thickness / hold_margin); level != samples[i].level || sharing.is_line(level))
                    merged.emplace_back(&samples[i], first + i);
        }
    }
    if (merged.empty())
        return;
    const AABBTreeLines::LinesDistancer<Line> sample_lines(std::move(lines));
    for (const auto &[sample, i] : merged) {
        const Side &side = sides[i], &facing = sides[std::get<1>(sample_lines.distance_from_lines_extra<false>(sample->facing))];
        if (facing.level == side.level)
            continue;
        const int level = sharing.level(sample->thickness / hold_margin);
        if (sharing.is_line(level) && (facing.level < side.level ? side : facing).length < min_line)
            sample->level = std::min(facing.level, side.level);
        else {
            sample->level  = level;
            sample->agreed = sharing.is_line(level);
        }
    }
}

// Gives the samples without a thickness beside real room one, if they are next to a thin part, or its walls would stay wide up to the corner.
void leave_thin_parts(Samples &samples, const Sharing &sharing)
{
    const size_t        n = samples.size();
    std::vector<size_t> found;
    for (size_t i = 0; i < n; ++i) {
        const Sample &sample = samples[i];
        if (sample.thickness != unknown || sample.room_over == 0. || sample.level != sharing.open_level() || sample.normal == Vec2d::Zero())
            continue;
        for (const size_t step : { size_t(1), n - 1 }) {
            size_t at = (i + step) % n;
            while (at != i && samples[at].thickness == unknown)
                at = (at + step) % n;
            if (samples[at].level <= sharing.loops) {
                found.push_back(i);
                break;
            }
        }
    }
    for (const size_t i : found)
        samples[i].thickness = min_room * samples[i].room_over;
}

// Which of the samples between two is the sharpest corner, 0 if none is sharp.
size_t sharpest_corner(const Samples &samples, size_t from, size_t gap)
{
    const size_t n     = samples.size();
    size_t       found = 0;
    double       least = 1.;
    for (size_t j = 1; j < gap; ++j)
        if (const size_t i = (from + j) % n; is_sharp(samples, i))
            if (const double cos = left_normal(samples[(i + n - 1) % n].point, samples[i].point).dot(left_normal(samples[i].point, samples[(i + 1) % n].point)); cos < least) {
                least = cos;
                found = j;
            }
    return found;
}

// Gives the samples of a corner the widths between those of its sides. Where the walls differ by more, they change at the corner.
void bridge_corners(Samples &samples, double room_from, double min_step)
{
    const size_t n = samples.size();
    size_t first = 0;
    while (first < n && samples[first].thickness == unknown)
        ++first;
    for (Sample &sample : samples)
        sample.room = sample.thickness >= room_from;
    for (size_t k = 0; k < n;) {
        const size_t from   = (first + k) % n;
        size_t       gap    = 1;
        double       length = step_length(samples, from);
        while (samples[(from + gap) % n].thickness == unknown) {
            length += step_length(samples, (from + gap) % n);
            ++gap;
        }
        const Sample &before = samples[from], &after = samples[(from + gap) % n];
        const bool    other_walls  = before.room != after.room || before.level != after.level;
        const bool    wider_before = before.room != after.room ? before.room : before.level > after.level;
        size_t        corner       = 0;
        if (other_walls) {
            // The first one after the thin part, whose walls stay wide up to there.
            for (size_t j = 1; j < gap && corner == 0; ++j)
                if (const size_t at = wider_before ? gap - j : j; is_sharp(samples, (from + at) % n))
                    corner = at;
        } else if (std::abs(before.width - after.width) > min_step)
            corner = sharpest_corner(samples, from, gap);
        double at = 0.;
        for (size_t j = 1; j < gap; ++j) {
            Sample       &sample = samples[(from + j) % n];
            const Sample &side   = (corner == 0 ? wider_before : j <= corner) ? before : after;
            at          += step_length(samples, (from + j - 1) % n);
            sample.width = other_walls || corner != 0 ? side.width : before.width + (after.width - before.width) * (length > 0. ? at / length : 0.);
            sample.room  = side.room;
            sample.step  = j == corner;
        }
        k += gap;
    }
}

// Lets the inner walls start a little earlier in a part about as thick as they need, where they would come and go along it.
void start_inner_walls(const std::vector<Samples> &all, Sharing &sharing)
{
    double thinner = 0., thicker = 0.;
    for (const Samples &samples : all)
        for (size_t i = 0; i < samples.size(); ++i)
            if (const double thickness = samples[i].thickness; std::abs(thickness - sharing.open_from) < about_as_thick * sharing.open_from)
                (thickness < sharing.open_from ? thinner : thicker) += step_length(samples, i);
    // All walls still need their minimum.
    const double inner_min = 0.5 * sharing.nominal_from - sharing.width.nominal;
    if (thicker > 0.5 * thinner && thinner > 0.1 * thicker)
        sharing.open_from = std::min(sharing.open_from, std::max((1. - early_share) * sharing.open_from, 2. * hold_margin * (sharing.width.min + inner_min)));
}

// Lets an outer wall keep its width on a short way from one thin part to the next, if the inner walls there can adapt to it.
// The thin parts are those without inner walls, or those where the outer wall is narrower to leave room for them.
void hold_widths(Samples &samples, const Sharing &sharing, const AABBTreeLines::LinesDistancer<Line> &contours, bool with_inner_walls)
{
    const size_t n       = samples.size();
    const double nominal = sharing.width.nominal;
    // What the inner walls of one side take at least and at most.
    const double least = hold_share * (0.5 * sharing.nominal_from - nominal), most = 0.5 * sharing.widen_from - nominal;
    // The corners beside a thin part belong to it.
    std::vector<bool> thin(n);
    for (size_t i = 0; i < n; ++i) {
        const Sample &sample = samples[i];
        thin[i] = with_inner_walls ? sample.level > sharing.loops && (sample.thickness == unknown ? i > 0 && thin[i - 1] : sample.thickness < sharing.nominal_from) :
                                     sample.level <= sharing.loops;
    }
    for (size_t begin = 0; begin < n; ++begin) {
        size_t before = (begin + n - 1) % n, after = begin;
        if (thin[begin] || ! thin[before])
            continue;
        double length = 0.;
        while (! thin[after]) {
            length += step_length(samples, after);
            after   = (after + 1) % n;
        }
        if (length > max_hold * nominal)
            continue;
        while (samples[before].thickness == unknown && thin[before])
            before = (before + n - 1) % n;
        while (samples[after].thickness == unknown && thin[after])
            after = (after + 1) % n;
        const double from = samples[before].width, to = samples[after].width;
        if (! thin[before] || ! thin[after] || (! with_inner_walls && std::min(from, to) < nominal))
            continue;
        std::vector<std::pair<size_t, double>> places;
        length = step_length(samples, before);
        for (size_t i = (before + 1) % n; i != after; i = (i + 1) % n) {
            places.emplace_back(i, length);
            length += step_length(samples, i);
        }
        const auto held    = [from, to, &length](double place) { return from + (to - from) * place / length; };
        double     missing = 0.;
        const bool fits    = std::all_of(places.begin(), places.end(), [&](const std::pair<size_t, double> &place) {
            Sample       sample = samples[place.first];
            const double width  = held(place.second);
            // Room for infill has to be as much wider as the walls are.
            const double room   = sharing.room_from() + 2. * (width - nominal);
            if (with_inner_walls && sample.level <= sharing.loops)
                return false;
            if (sample.thickness >= sharing.room_from())
                measure_thickness(sample, contours, room);
            if (sample.thickness == unknown || sample.thickness >= room || sample.thickness >= 2. * (width + least)) {
                missing = 0.;
                return sample.thickness >= room || sample.thickness <= 2. * (width + most);
            }
            // A line of gap fill may need that space.
            if (sharing.line > 0.)
                return false;
            missing += step_length(samples, place.first) * std::max(0., 0.5 * sample.thickness - width);
            return hold_margin * sample.thickness >= 2. * width && missing <= Slic3r::sqr(hold_open * nominal); });
        if (fits)
            for (const auto &[i, place] : places) {
                samples[i].width = held(place);
                samples[i].step  = false;
            }
    }
}

// The middles of the joints too wide for the widest walls, for each wall count.
using WideJoints = std::vector<std::optional<AABBTreeLines::LinesDistancer<Line>>>;

// Widens the walls in the joints of thin parts if that closes the pocket between them. Returns whether it did.
bool fill_joints(Samples &samples, const Sharing &sharing, const ExPolygon &area, const AABBTreeLines::LinesDistancer<Line> &contours, WideJoints &wide_joints,
                 const std::function<double(const Point &)> &open_near)
{
    bool         filled = false;
    const size_t n      = samples.size();
    const auto   thin   = [&samples, n](size_t i) { return samples[i % n].thickness != unknown && samples[i % n].thickness != open; };
    for (size_t i = 0; i < n; ++i) {
        if (! thin(i) || thin(i + 1))
            continue;
        size_t count = 1;
        while (! thin(i + count))
            ++count;
        const Sample &from = samples[i], &to = samples[(i + count) % n];
        if (from.level > sharing.loops || from.level != to.level || from.room || to.room)
            continue;
        const double        most  = 2. * from.level * sharing.width.max;
        const double        limit = most + 0.4 * sharing.width.max;
        std::vector<double> circles(count, 0.);
        double              widest = 0.;
        Point               middle;
        for (size_t k = 1; k < count; ++k)
            // At a corner a wider wall would close the thin part beside it.
            if (const Sample &sample = samples[(i + k) % n]; sample.normal != Vec2d::Zero()) {
                circles[k] = inscribed_circle(sample.point, sample.normal, contours, limit);
                if (circles[k] > widest) {
                    widest = circles[k];
                    middle = sample.point + (sample.normal * (0.5 * widest)).cast<coord_t>();
                }
            }
        // Otherwise there is no pocket.
        if (widest < 1.15 * 2. * from.level * std::max(from.width, to.width))
            continue;
        // The circles at the samples can miss the widest place, and then the sides of a joint would disagree.
        std::optional<AABBTreeLines::LinesDistancer<Line>> &wide = wide_joints[from.level];
        if (! wide)
            wide.emplace(to_lines(offset_ex(area, -0.5f * float(limit), jtRound, scaled<double>(0.002))));
        // Infill has room in it.
        bool too_wide = false;
        for (size_t k = 1; k < count && ! too_wide && ! wide->get_lines().empty(); ++k)
            too_wide = wide->distance_from_lines<false>(samples[(i + k) % n].point) < 0.5 * limit + 0.1 * sharing.width.nominal;
        if (too_wide || (sharing.max_open_joint > 0. && open_near(middle) < sharing.max_open_joint))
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
        const Vec2d  in   = left_normal(before, corner), on = left_normal(corner, after);
        const double dot  = in.dot(on);
        const double first = thin_before ? 0.5 * thickness : nominal_depth, second = thin_before ? nominal_depth : 0.5 * thickness;
        return corner.cast<double>() + (in * (first - dot * second) + on * (second - dot * first)) / (1. - dot * dot);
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

// Where a thin part ends askew, keeps the walls of the side that ends first wide up to the end of the other, or to their own corner.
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

// Calls fn with the samples up to a distance or the end of the thin part or room. Returns the one behind a gradual end and its distance.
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

// Spreads the steps between widths over a length. Next to room for infill the walls of a thin part keep theirs, or a gap would open.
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

// The widths of a wall before and after each point of an ExPolygon. They differ only at a corner where the wall changes.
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
        return transformed([step = width_step()](float width) { return float(std::max(coord_t(std::lround(width / double(step))), coord_t(1)) * step); });
    }
};

// What the walls with these widths leave open, but for slits.
ExPolygons open_places(const std::vector<Samples> &all, double nominal)
{
    ExPolygon area;
    Widths    widths;
    area.holes.resize(all.size() - 1);
    for (size_t i = 0; i < all.size(); ++i) {
        const Samples &samples = all[i];
        widths.add_contour();
        for (size_t j = 0; j < samples.size(); ++j) {
            area.contour_or_hole(i).points.push_back(samples[j].point);
            widths.push_back(samples[j].width, samples[j].step ? samples[(j + 1) % samples.size()].width : samples[j].width);
        }
    }
    const Widths offsets = widths.scaled(-1.f);
    return opening_ex(variable_offset_inner_ex(area, offsets.arriving, DefaultMiterLimit, &offsets.leaving), 0.025f * float(nominal));
}

// Drops points that nearly coincide and spikes without a width, as neither has a direction to go by.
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

void clean_contours(ExPolygon &area)
{
    for (size_t i = 0; i < area.num_contours(); ++i)
        clean_contour(area.contour_or_hole(i).points);
    remove_degenerate(area.holes);
}

// The wall widths along the contours of an area.
class WidthField
{
public:
    // Contours of the area cut into steps, and the wall width at each of their points.
    ExPolygon area;
    Widths    widths;
    bool      joints_filled = false;

    // Returns nothing if all walls are nominal.
    static std::optional<WidthField> fit(ExPolygon area, Sharing sharing, bool allow_filling_joints)
    {
        clean_contours(area);
        const double                              nominal = sharing.width.nominal;
        const AABBTreeLines::LinesDistancer<Line> contours(to_lines(area));
        std::vector<Samples>                      all;
        bool                                      varies = false;
        for (size_t i = 0; i < area.num_contours(); ++i) {
            Samples &samples = all.emplace_back(sample_contour(area.contour_or_hole(i).points, 0.5 * nominal));
            for (Sample &sample : samples) {
                measure_thickness(sample, contours, sharing.room_from());
                // The walls would widen for a moment only.
                if (sample.thickness > sharing.widen_from && sample.thickness < sharing.widen_to && in_sharp_taper(sample))
                    sample.thickness = open;
            }
        }
        if (sharing.pocket_to > sharing.room_from() && measure_pockets(all, sharing, area, contours))
            sharing.close_pockets();
        if (sharing.steady && sharing.widen_from > 0. && sharing.line == 0.)
            start_inner_walls(all, sharing);
        find_rooms(all, sharing, area);
        const bool small = area.holes.empty() && area.area() < 6. * Slic3r::sqr(double(sharing.width.max));
        for (Samples &samples : all) {
            varies |= std::any_of(samples.begin(), samples.end(), [](const Sample &sample) { return sample.thickness != unknown && sample.thickness != open; });
            ignore_views(samples, sharing, contours);
            if (small)
                ignore_far_corners(samples, 1.5 * nominal, contours);
        }
        if (! varies)
            return std::nullopt;
        if (sharing.line > 0.) {
            // Where both a line and the next walls fit, leave room for what the area has more of.
            double lines = 0.;
            for (const Samples &samples : all)
                for (size_t i = 0; i < samples.size(); ++i)
                    if (const double thickness = samples[i].thickness; thickness >= sharing.line_to)
                        lines -= step_length(samples, i);
                    else if (thickness >= sharing.line_from && thickness < sharing.open_from)
                        lines += step_length(samples, i);
            if (lines >= 0.)
                sharing.open_from = sharing.line_to;
        }

        WidthField out;
        out.m_nominal = nominal;
        for (Samples &samples : all) {
            const auto known = std::find_if(samples.begin(), samples.end(), [](const Sample &s) { return s.thickness != unknown; });
            // A corner continues the side before it.
            if (known != samples.end())
                std::rotate(samples.begin(), known, samples.end());
            int level = sharing.open_level();
            for (Sample &sample : samples) {
                if (sample.thickness != unknown)
                    level = sharing.level(sample.thickness);
                else if (sample.room_over > 0.)
                    level = sharing.open_level();
                sample.level = level;
            }
            close_knobs(samples, sharing);
            while (merge_short_stretch(samples, sharing, 8. * nominal));
        }
        agree_across(all, sharing, 2.25 * sharing.open_from);
        // That may leave short stretches again.
        for (Samples &samples : all)
            while (merge_short_stretch(samples, sharing, 8. * nominal));

        for (Samples &samples : all)
            leave_thin_parts(samples, sharing);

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
                if (sharing.steady && sharing.widen_from > 0.)
                    for (const bool with_inner_walls : { false, true })
                        hold_widths(samples, sharing, contours, with_inner_walls);
                append_thin_ends(samples, thin_ends);
            }
        }

        out.area.holes.resize(area.holes.size());
        WideJoints wide_joints(sharing.loops + 1);
        for (Samples &samples : all) {
            extend_thin_ends(samples, thin_ends, sharing);
            smooth_widths(samples, nominal);
        }
        // Found at the first joint, before any is filled.
        std::optional<ExPolygons> places;
        const auto open_near = [&places, &all, nominal](const Point &middle) {
            if (! places)
                places = open_places(all, nominal);
            double open = 0.;
            for (const ExPolygon &place : *places)
                if ((place.contour.centroid() - middle).cast<double>().norm() < nominal || place.contains(middle))
                    open += place.area();
            return open;
        };
        for (size_t i = 0; i < all.size(); ++i) {
            Samples &samples = all[i];
            if (allow_filling_joints)
                out.joints_filled |= fill_joints(samples, sharing, area, contours, wide_joints, open_near);
            Points      &points = out.area.contour_or_hole(i).points;
            const size_t n      = samples.size();
            std::vector<size_t> kept;
            for (size_t j = 0; j < n; ++j) {
                // Along a side with walls of one width the points next to its ends are enough.
                const auto same = [&](size_t k) { return samples[k].cut && std::abs(samples[k].width - samples[kept.back()].width) < 0.1 * width_step(); };
                if (j == 0 || ! samples[j - 1].cut || ! same(j) || ! same((j + 1) % n))
                    kept.push_back(j);
            }
            out.widths.add_contour();
            for (size_t k = 0; k < kept.size(); ++k) {
                const Sample &sample  = samples[kept[k]], &next = samples[kept[(k + 1) % kept.size()]];
                const double  leaving = sample.step ? samples[(kept[k] + 1) % n].width : sample.width;
                points.push_back(sample.point);
                out.widths.push_back(sample.width, leaving);
                out.m_lines.emplace_back(sample.point, next.point);
                out.m_line_widths.push_back({ leaving, next.width, sample.step, next.step });
                out.m_widest = std::max(out.m_widest, sample.width);
            }
        }
        out.m_distancer = AABBTreeLines::LinesDistancer<Line>(out.m_lines);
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
                const auto [width, unsure] = nearest(point, next - point);
                const bool ambiguous = unsure || left_normal(prev, point).dot(left_normal(point, next)) < facing_cos;
                const auto of_edge   = [&, width = width](const Point &other, double direction) {
                    return ambiguous || (other - point).cast<double>().norm() > m_nominal ? beside(point, other, direction, width) : width; };
                out.push_back(of_edge(prev, -1.), of_edge(next, 1.));
            }
        }
        return out;
    }

private:
    struct LineWidth
    {
        double begin, end;
        // Whether the wall has another width beyond that end.
        bool   step_before, step_after;
    };

    double width_on(size_t idx, double t) const
    {
        return m_line_widths[idx].begin + std::clamp(t, 0., 1.) * (m_line_widths[idx].end - m_line_widths[idx].begin);
    }

    // The width at the nearest side, and whether another one is as near there or the centerline does not run along it.
    std::pair<double, bool> nearest(const Point &point, const Vec2crd &direction) const
    {
        const size_t idx = std::get<1>(m_distancer.distance_from_lines_extra<false>(point));
        const Vec2d  v   = m_lines[idx].vector().cast<double>();
        const double t   = (point - m_lines[idx].a).cast<double>().dot(v) / std::max(1., v.squaredNorm());
        return { width_on(idx, t), (t <= 0. && m_line_widths[idx].step_before) || (t >= 1. && m_line_widths[idx].step_after) ||
                                   v.normalized().dot(direction.cast<double>().normalized()) < facing_cos };
    }

    // The width of an edge of the centerline next to its end, from the side it runs along, which at a corner may not be the nearest.
    double beside(const Point &end, const Point &other, double direction, double nearest_width) const
    {
        const Vec2d  edge   = (other - end).cast<double>();
        const double length = edge.norm();
        const Vec2d  point  = end.cast<double>() + edge * std::min(0.5, 0.125 * m_nominal / std::max(1., length));
        double       width  = nearest_width;
        double       least  = 0.1 * m_nominal;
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
        return std::abs(width - nearest_width) < 2 * width_step() ? nearest_width : width;
    }

    Lines                               m_lines;
    std::vector<LineWidth>              m_line_widths;
    double                              m_nominal = 0.;
    double                              m_widest  = 0.;
    AABBTreeLines::LinesDistancer<Line> m_distancer;
};

// Removes the parts thinner than twice the delta. Corners stay sharp, but one cut short must not grow past its end.
ExPolygons without_thin_parts(const ExPolygons &areas, float delta)
{
    return intersection_ex(opening(areas, delta, jtMiter, corner_miter_limit), areas);
}

// Removes the parts of the centerlines where the walls of both sides do not fit next to each other. Short ones stay,
// as in a shallow step or a tip: the walls overlap a little there, but what is left would get a line as short.
ExPolygons without_narrow_loops(const ExPolygons &centerlines, float half_min, float width, bool round_ends)
{
    ExPolygons out = without_thin_parts(centerlines, half_min);
    ExPolygons narrow = opening_ex(diff_ex(centerlines, out), 0.25f * half_min);
    if (! narrow.empty()) {
        const ExPolygons far = diff_ex(narrow, offset_ex(out, 1.5f * width));
        const ExPolygons almost = without_thin_parts(centerlines, float(narrow_share) * half_min);
        const auto       cut = std::stable_partition(narrow.begin(), narrow.end(), [&far, &almost, half_min, width](const ExPolygon &part) {
            if (part.area() < 4. * Slic3r::sqr(width) && diff_ex(offset_ex(part, -0.1f * half_min), almost).empty())
                return true;
            const BoundingBox bounds = get_extents(part);
            return std::none_of(far.begin(), far.end(), [&](const ExPolygon &piece) {
                return bounds.overlap(get_extents(piece)) && ! intersection_ex(part, piece).empty(); });
        });
        // A sharp end would run on along one side of what is cut off.
        if (round_ends && cut != narrow.end()) {
            const ExPolygons near_cut = offset_ex(ExPolygons(cut, narrow.end()), 2.f * half_min);
            out = union_ex(diff_ex(out, near_cut), intersection_ex(opening_ex(centerlines, half_min, jtRound, scaled<double>(0.005)), near_cut));
        }
        narrow.erase(cut, narrow.end());
        append(out, std::move(narrow));
        out = closing_ex(out, scaled<float>(0.01));
    }
    for (ExPolygon &centerline : out)
        clean_contours(centerline);
    out.erase(std::remove_if(out.begin(), out.end(), [half_min](const ExPolygon &centerline) { return centerline.area() < 3. * Slic3r::sqr(half_min); }), out.end());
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

// Where a wall changes its width at an outer corner, the round end of the wider line would stick out, so it ends before the corner.
void shorten_wider_line(std::vector<ExtrusionJunction> &before, std::vector<ExtrusionJunction> &after)
{
    const Point  corner = before.back().p;
    const Vec2d  in = (corner - before[before.size() - 2].p).cast<double>(), on = (after[1].p - corner).cast<double>();
    // The part is on the right.
    const double turn = cross2(on.normalized(), in.normalized());
    if (turn <= 0.)
        return;
    const double excess  = 0.5 * double(before.back().w - after.front().w);
    const bool   narrows = excess > 0.;
    // The other end of a single edge may have to move too.
    const double reach   = narrows ? (before.size() > 2 ? 1. : 0.5) * in.norm() : (after.size() > 2 ? 1. : 0.5) * on.norm();
    const Point  end     = corner + ((narrows ? in : on).normalized() * (narrows ? -1. : 1.) * std::min(std::abs(excess) / turn, reach)).cast<coord_t>();
    if (narrows) {
        before.back().p = end;
        after.insert(after.begin(), ExtrusionJunction(end, after.front().w, coord_t(after.front().perimeter_index)));
    } else {
        after.front().p = end;
        before.emplace_back(end, before.back().w, coord_t(before.back().perimeter_index));
    }
}

// Whether a wall changes its width between two junctions at the same place.
bool changes(const ExtrusionJunction &a, const ExtrusionJunction &b) { return a.p == b.p && a.w != b.w; }

// Clipping a wall against the layer below drops points that coincide. Lines this short are not extruded.
void separate_steps(std::vector<ExtrusionJunction> &junctions)
{
    for (size_t i = 1; i + 1 < junctions.size(); ++i)
        if (changes(junctions[i - 1], junctions[i]))
            junctions[i].p += ((junctions[i + 1].p - junctions[i].p).cast<double>().normalized() * (0.5 * SCALED_EPSILON)).cast<coord_t>();
}

// Drops points that hardly matter. Where the width changes, the simplification of the exported paths would keep them.
void simplify(ExtrusionLine &wall, coord_t nominal)
{
    wall.simplify(int64_t(nominal) * int64_t(nominal), int64_t(Slic3r::sqr(scaled<double>(0.01))), Arachne::meshfix_maximum_extrusion_area_deviation());
}

// Simplifies a wall without moving the corners where its width changes, and gives those their final shape.
void finish_wall(ExtrusionLine &wall, coord_t nominal)
{
    if (! changes(wall.junctions.back(), wall.junctions.front())) {
        simplify(wall, nominal);
        return;
    }
    std::vector<std::vector<ExtrusionJunction>> pieces;
    for (auto begin = wall.junctions.begin(); begin != wall.junctions.end();) {
        auto end = std::adjacent_find(begin, wall.junctions.end(), changes);
        if (end != wall.junctions.end())
            ++end;
        ExtrusionLine piece(wall.inset_idx, false);
        piece.junctions.assign(begin, end);
        simplify(piece, nominal);
        pieces.emplace_back(std::move(piece.junctions));
        begin = end;
    }
    // An inner wall sticks out into the wall around it only, which helps to fill the corner.
    if (wall.inset_idx == 0)
        for (size_t i = 0; i < pieces.size(); ++i)
            shorten_wider_line(pieces[i], pieces[(i + 1) % pieces.size()]);
    std::vector<ExtrusionJunction> junctions;
    for (std::vector<ExtrusionJunction> &piece : pieces)
        append(junctions, std::move(piece));
    separate_steps(junctions);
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
std::vector<SharpCorner> find_sharp_corners(const ExPolygons &outline, const TangoWallsParams &params)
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
                const double circle = inscribed_circle(corner, middle, *contours, limit);
                const auto   beside = [&](const Point &end, const Vec2d &normal) {
                    const Vec2d along = (end - corner).cast<double>();
                    return inscribed_circle(corner + (along * std::min(0.5, circle / along.norm())).cast<coord_t>(), normal, *contours, limit);
                };
                if (circle <= most && std::min(beside(before, in), beside(after, on)) >= inner_from)
                    out.push_back({ corner, middle, circle });
            }
        }
    }
    return out;
}

// Splits the corners in two, so that the offsets cut them flat, where a round line would not reach. Keeps to their order in the outline.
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
void remove_open_corners(std::vector<SharpCorner> &corners, const TangoWalls &walls)
{
    ExPolygons open = walls.inner_area;
    append(open, walls.gaps);
    const AABBTreeLines::LinesDistancer<Line> spaces(to_lines(opening_ex(open, scaled<float>(0.04))));
    corners.erase(std::remove_if(corners.begin(), corners.end(), [&spaces](const SharpCorner &corner) {
        const Point middle = corner.point + (corner.middle * (0.5 * corner.circle)).cast<coord_t>();
        return ! spaces.get_lines().empty() && spaces.distance_from_lines<true>(middle) < 0.5 * corner.circle;
    }), corners.end());
}

void append_walls(const ExPolygon &centerline, size_t depth, const Widths &widths, VariableWidthLines &out)
{
    for (size_t i = 0; i <= centerline.holes.size(); ++i)
        out.emplace_back(closed_wall(i == 0 ? centerline.contour : centerline.holes[i - 1], depth, widths.arriving[i], widths.leaving[i]));
}

// The parts too wide for a single line, which get walls. Short changes between both are not worth it.
ExPolygons parts_with_loops(const ExPolygons &areas, const TangoWallsParams::Width &width)
{
    const auto length = [&width](const ExPolygon &part) { return part.area() / double(width.max); };
    ExPolygons out;
    for (const ExPolygon &area : areas) {
        ExPolygons wide = without_thin_parts({ area }, 0.5f * float(width.max));
        // Where thin strokes meet they are a little wider.
        wide.erase(std::remove_if(wide.begin(), wide.end(), [&](const ExPolygon &part) {
            return part.area() < 0.5 * area.area() && length(part) < 8. * width.nominal && offset_ex(part, -0.5f * 1.35f * float(width.max)).empty();
        }), wide.end());
        if (wide.empty()) {
            // A narrow loop keeps the shape of a pin, a line would make it longer.
            if (area.area() < 2. * Slic3r::sqr(double(width.max)) && ! offset_ex(area, -1.03f * float(width.min)).empty())
                out.push_back(area);
            continue;
        }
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

// Removes the strips between fixed outer walls that are too thin for inner walls, so that these run straight past them.
// Tips stay, and short necks that the walls may squeeze through.
ExPolygons without_strips(const ExPolygons &areas, const TangoWallsParams::Width &width)
{
    ExPolygons out  = without_thin_parts(areas, float(width.min) - float(SCALED_EPSILON));
    ExPolygons thin = diff_ex(areas, out, ApplySafetyOffset::Yes);
    thin.erase(std::remove_if(thin.begin(), thin.end(), [&](const ExPolygon &part) {
        const bool neck = intersection_ex(offset_ex(part, 0.05f * float(width.nominal)), out).size() > 1;
        return part.area() > (neck ? 6. : 1.5) * Slic3r::sqr(double(width.nominal)); }), thin.end());
    if (thin.empty())
        return out;
    append(out, std::move(thin));
    return union_safety_offset_ex(out);
}

// Whether some of an area has room for one line only, and one can fill the rest.
bool suits_one_line(const ExPolygon &area, const TangoWallsParams::Width &width)
{
    const auto length = [&width](const ExPolygon &part) { return part.area() / double(width.max); };
    for (const ExPolygon &part : without_thin_parts({ area }, 0.5f * 1.05f * float(width.max)))
        if (length(part) >= 8. * width.nominal || ! offset_ex(part, -0.5f * 1.35f * float(width.max)).empty())
            return false;
    const ExPolygons narrow = diff_ex(ExPolygons{ area }, without_thin_parts({ area }, float(width.min)), ApplySafetyOffset::Yes);
    return std::any_of(narrow.begin(), narrow.end(), [&](const ExPolygon &part) { return length(part) >= 2. * width.nominal; });
}

// A line for a part hardly longer than wide, just long enough for its volume. It runs there and back, further apart the less room there is
// at the ends, as a line to both ends would reach past them.
ThickPolyline short_line(const ExPolygon &part, const TangoWallsParams::Width &limits)
{
    const Polygon hull   = Geometry::convex_hull(part.contour.points);
    const auto    extent = [&hull](const Vec2d &direction) {
        const auto [from, to] = std::minmax_element(hull.points.begin(), hull.points.end(), [&direction](const Point &a, const Point &b) {
            return (b - a).cast<double>().dot(direction) > 0.; });
        return (*to - *from).cast<double>().dot(direction);
    };
    Vec2d  along;
    double narrowest = std::numeric_limits<double>::max();
    for (const Line &side : hull.lines()) {
        const Vec2d direction = side.vector().cast<double>().normalized();
        if (const double across = extent(Vec2d(-direction.y(), direction.x())); across < narrowest) {
            narrowest = across;
            along     = direction;
        }
    }
    const double  width  = std::clamp(part.area() / extent(along), double(limits.min), double(limits.max));
    const double  reach  = 0.25 * part.area() / width;
    const double  apart  = std::max(0., 0.5 * reach - 0.25 * (extent(along) - narrowest));
    const Point   middle = part.contour.centroid();
    const Point   ahead  = (along * (reach - apart)).cast<coord_t>(), aside = (Vec2d(-along.y(), along.x()) * apart).cast<coord_t>();
    ThickPolyline line;
    line.points = { middle - ahead - aside, middle + ahead - aside, middle + ahead + aside, middle - ahead + aside, middle - ahead - aside };
    line.remove_duplicate_points();
    line.width.assign(2 * (line.points.size() - 1), width);
    return line;
}

// The direction in which a line leaves its first point, beyond the joint there.
Vec2d direction(const ThickPolyline &line)
{
    const Point &start = line.points.front();
    return (*std::find_if(line.points.begin() + 1, line.points.end() - 1, [&](const Point &point) {
        return (point - start).cast<double>().norm() > 0.5 * line.width.front(); }) - start).cast<double>().normalized();
}

// The lines of the medial axis of a thin part, from joint to joint.
ThickPolylines axis_lines(const ExPolygon &part, const TangoWallsParams &params)
{
    ThickPolylines axis, lines;
    // No upper limit, as it would break the axis where strokes join.
    Geometry::MedialAxis(params.min_feature, std::numeric_limits<double>::max(), part, true).build(&axis);
    std::set<Point> joints;
    for (const ThickPolyline &line : axis) {
        joints.insert(line.first_point());
        joints.insert(line.last_point());
    }
    // At a joint the axis goes on along one line and stops along another.
    for (const ThickPolyline &line : axis) {
        bool cut = true;
        for (const ThickLine &piece : line.thicklines())
            if (piece.a != piece.b) {
                if (cut || joints.count(piece.a) > 0)
                    lines.emplace_back().points.push_back(piece.a);
                cut = false;
                lines.back().points.push_back(piece.b);
                lines.back().width.insert(lines.back().width.end(), { piece.a_width, piece.b_width });
            }
    }
    return lines;
}

// Lines through the middle of a thin part, up to where their round ends reach its ends, or to the end of a wall there.
// They run straight through joints, without short forks.
ThickPolylines middle_lines(const ExPolygon &part, const Polylines &seams, const TangoWallsParams &params)
{
    ThickPolylines                       lines = axis_lines(part, params);
    std::map<Point, std::vector<size_t>> joints;
    for (size_t i = 0; i < lines.size(); ++i) {
        joints[lines[i].first_point()].push_back(i);
        joints[lines[i].last_point()].push_back(i);
    }

    const auto start_at = [&lines](const Point &joint, size_t i) -> ThickPolyline & {
        if (lines[i].first_point() != joint)
            lines[i].reverse();
        return lines[i];
    };
    const auto leave = [&joints](const Point &joint, size_t i) { std::vector<size_t> &at = joints[joint]; at.erase(std::find(at.begin(), at.end(), i)); };
    // The wall whose end a circle on the axis touches. Between two of them the axis is no fork.
    const auto end_of_wall = [&](const Point &middle, double width, double tolerance = 0.25) {
        const Polyline *out = nullptr;
        for (const Polyline &seam : seams)
            if ((middle.projection_onto(seam) - middle).cast<double>().norm() < 0.5 * width + tolerance * params.outer.min) {
                if (out != nullptr)
                    return static_cast<const Polyline *>(nullptr);
                out = &seam;
            }
        return out;
    };
    const auto runs_along_wall = [&](const ThickPolyline &line, size_t i) {
        return end_of_wall(Line(line.points[i], line.points[i + 1]).midpoint(), 0.5 * (line.width[2 * i] + line.width[2 * i + 1]), 0.125) != nullptr; };
    for (bool changed = true; changed;) {
        changed = false;
        for (auto &[joint, at] : joints) {
            if (at.size() == 1) {
                const size_t   i      = at.front();
                ThickPolyline &line   = start_at(joint, i);
                size_t         along  = 0;
                double         length = 0.;
                if (line.endpoints.first)
                    continue;
                // Around the end of a wall the axis forks into the corners. Lead to the middle of that end instead.
                for (; along + 1 < line.points.size() && runs_along_wall(line, along); ++along)
                    length += (line.points[along + 1] - line.points[along]).cast<double>().norm();
                if (along > 0 && length + 1.5 * line.width.front() > 2. * line.width[2 * along - 1])
                    continue;
                if (along + 1 == line.points.size()) {
                    if (joints[line.last_point()].size() > 1) {
                        at.clear();
                        leave(line.last_point(), i);
                        line.clear();
                        changed = true;
                    }
                    continue;
                }
                line.points.erase(line.points.begin(), line.points.begin() + along);
                line.width.erase(line.width.begin(), line.width.begin() + 2 * along);
                const Point    end   = line.first_point();
                const coordf_t width = line.width.front();
                if (const Polyline *wall = end_of_wall(end, width)) {
                    Polyline half = *wall;
                    half.clip_end(0.5 * half.length());
                    const Point middle = half.last_point();
                    line.points.insert(line.points.begin(), (middle - end).cast<double>().norm() < 1.5 * width ? middle : end.projection_onto(*wall));
                    line.width.insert(line.width.begin(), 2, width);
                    line.endpoints.first = true;
                }
                if (line.first_point() != joint) {
                    at.clear();
                    joints[line.first_point()].push_back(i);
                    changed = true;
                }
                continue;
            }
            // The end of a line may bend a little.
            double least = (at.size() > 2 ? 0.5 : 0.1) * params.outer.nominal;
            size_t fork  = lines.size();
            for (const size_t i : at)
                if (const ThickPolyline &line = start_at(joint, i); joints[line.last_point()].size() == 1) {
                    const bool to_wall = ! line.endpoints.second && end_of_wall(line.last_point(), line.width.back()) != nullptr;
                    if (const double beyond = line.length() + 0.5 * ((to_wall ? 2. : 1.) * line.width.back() - line.width.front()); beyond < least) {
                        least = beyond;
                        fork  = i;
                    }
                }
            if (fork < lines.size()) {
                joints[lines[fork].last_point()].clear();
                leave(joint, fork);
                lines[fork].clear();
                changed = true;
            }
        }
    }
    // Whether they end away from joints and walls.
    for (ThickPolyline &line : lines)
        if (! line.empty())
            line.endpoints = { ! line.endpoints.first && joints[line.first_point()].size() == 1, ! line.endpoints.second && joints[line.last_point()].size() == 1 };

    for (auto &[joint, at] : joints)
        while (true) {
            double straightest = std::numeric_limits<double>::max();
            size_t one = 0, two = 0;
            for (size_t i = 0; i < at.size(); ++i)
                for (size_t j = i + 1; j < at.size(); ++j)
                    if (const ThickPolyline &a = start_at(joint, at[i]), &b = start_at(joint, at[j]); ! a.is_closed() && ! b.is_closed())
                        if (const double cos = direction(a).dot(direction(b)); cos < straightest) {
                            straightest = cos;
                            one         = at[i];
                            two         = at[j];
                        }
            if (one == two)
                break;
            ThickPolyline &line = lines[one], &next = lines[two];
            line.reverse();
            line.points.insert(line.points.end(), next.points.begin() + 1, next.points.end());
            line.width.insert(line.width.end(), next.width.begin(), next.width.end());
            line.endpoints.second = next.endpoints.second;
            leave(joint, one);
            leave(joint, two);
            std::vector<size_t> &beyond = joints[next.last_point()];
            *std::find(beyond.begin(), beyond.end(), two) = one;
            next.clear();
        }

    // What is left between two joints close to each other.
    lines.erase(std::remove_if(lines.begin(), lines.end(), [](const ThickPolyline &line) {
        return line.empty() || (! line.endpoints.first && ! line.endpoints.second && line.length() < 0.25 * (line.width.front() + line.width.back())); }), lines.end());
    return lines;
}

// Moves the free ends of a line back to where their round ends touch the outline, which those of a line wider than the part would cross.
// A short line keeps at least half of its length, as its plastic is needed.
void fit_ends(ThickPolyline &line, const AABBTreeLines::LinesDistancer<Line> &outline)
{
    const double longest = 0.25 * line.length();
    for (int end = 0; end < 2; ++end) {
        if (line.endpoints.second) {
            const Point last  = line.last_point();
            const Vec2d round = (last - line.points[line.points.size() - 2]).cast<double>().normalized() * (0.5 * line.width.back());
            if (const auto crossed = outline.intersections_with_line<true>(Line(last, last + round.cast<coord_t>())); ! crossed.empty()) {
                line.clip_end(std::min(longest, round.norm() - (crossed.front().first - last).cast<double>().norm()));
                line.width.resize(2 * line.points.size() - 2);
            }
        }
        line.reverse();
    }
}

// Whether what a line covers with its round ends is hardly longer than wide.
bool is_compact(const ThickPolyline &line)
{
    double area = 0.5 * (Slic3r::sqr(line.width.front()) + Slic3r::sqr(line.width.back()));
    for (const ThickLine &piece : line.thicklines())
        area += 0.5 * (piece.a_width + piece.b_width) * piece.length();
    return Slic3r::sqr(line.length() + 0.5 * (line.width.front() + line.width.back())) < 2. * area;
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

// Whether a thin part is only the short end of a sharp tip, narrowing to a point from where two walls do not fit any more.
bool is_tip_end(const ExPolygon &gap, const Polylines &seams, const TangoWallsParams::Width &width)
{
    if (seams.size() != 1 || ! gap.holes.empty())
        return false;
    const Line base(seams.front().first_point(), seams.front().last_point());
    double     length = 0.;
    for (const Point &point : gap.contour.points)
        length = std::max(length, base.perp_distance_to(point));
    return base.length() < 2. * width.min && length < 3. * width.nominal && gap.area() < 0.7 * length * base.length();
}

// Whether a thin part is only a shallow step beside a wall.
bool is_shallow_step(const ExPolygon &gap, const Polylines &seams, double min_step)
{
    return seams.size() == 1 && gap.area() < min_step * seams.front().length();
}

// Lines through the middle of the parts too thin for a wall on each side.
void append_thin_walls(const ExPolygons &gaps, const ExPolygons &outline, const ExPolygons &walls, const TangoWallsParams &params, VariableWidthLines &out)
{
    const AABBTreeLines::LinesDistancer<Line> contours(to_lines(outline));
    const AABBTreeLines::LinesDistancer<Line> wall_contours(to_lines(walls));
    const auto seams_of = [&](const ExPolygon &gap) { return walls.empty() ? Polylines() : seams_with_walls(gap, wall_contours, contours); };
    const auto needless = [&params](const ExPolygon &gap, const Polylines &seams) {
        return is_tip_end(gap, seams, params.outer) || is_shallow_step(gap, seams, params.min_step); };
    ExPolygons parts    = opening_ex(gaps, 0.5f * float(params.min_feature));
    // A higher limit cuts off so much of a tip that the rest would not look like one.
    if (const double tip_width = 0.3 * params.outer.nominal; params.min_feature > tip_width) {
        parts = opening_ex(gaps, 0.5f * float(tip_width));
        parts.erase(std::remove_if(parts.begin(), parts.end(), [&](const ExPolygon &gap) { return needless(gap, seams_of(gap)); }), parts.end());
        parts = opening_ex(parts, 0.5f * float(params.min_feature));
    }
    for (const ExPolygon &gap : parts) {
        const Polylines seams = seams_of(gap);
        if (needless(gap, seams))
            continue;
        ThickPolylines lines = middle_lines(gap, seams, params);
        lines.erase(std::remove_if(lines.begin(), lines.end(), [](const ThickPolyline &line) { return line.endpoints.first && line.endpoints.second && is_compact(line); }), lines.end());
        for (ThickPolyline &line : lines) {
            for (coordf_t &width : line.width)
                width = std::clamp(width, coordf_t(params.outer.min), coordf_t(params.outer.max));
            fit_ends(line, contours);
        }
        if (lines.empty())
            if (ThickPolyline line = short_line(gap, params.outer); std::any_of(outline.begin(), outline.end(), [&line](const ExPolygon &area) { return area.contains(line); }))
                lines.emplace_back(std::move(line));
        for (const ThickPolyline &line : lines) {
            ExtrusionLine &wall = out.emplace_back(0, true);
            for (size_t j = 0; j < line.points.size(); ++j)
                wall.junctions.emplace_back(line.points[j], coord_t(line.width[j == 0 ? 0 : 2 * j - 1]), 0);
            simplify(wall, params.outer.nominal);
        }
    }
}

// Prints the short lines next to a small loop together with it, as each would need a travel move of its own. The loop opens where they are,
// and becomes two walls with a line on both of its sides.
void join_short_lines(VariableWidthLines &lines, const TangoWallsParams::Width &width, const ExPolygons &areas)
{
    // Where a line goes on along a loop: after which junction, and how far along it.
    struct Place
    {
        size_t            loop;
        double            distance, at;
        size_t            before;
        ExtrusionJunction junction;
        bool              from_back;
    };
    const double max_line = 3. * width.nominal, max_loop = 50. * width.nominal;
    std::vector<double> loop_lengths(lines.size(), 0.);
    for (size_t i = 0; i < lines.size(); ++i)
        if (lines[i].is_closed)
            if (const double length = double(lines[i].getLength()); length < max_loop)
                loop_lengths[i] = length;
    const auto nearest = [&lines](size_t loop, const Point &point, bool from_back) {
        const std::vector<ExtrusionJunction> &junctions = lines[loop].junctions;
        Place  out{ loop, std::numeric_limits<double>::max(), 0., 0, junctions.front(), from_back };
        double at = 0.;
        for (size_t i = 0; i + 1 < junctions.size(); ++i) {
            const Vec2d  side   = (junctions[i + 1].p - junctions[i].p).cast<double>(), to = (point - junctions[i].p).cast<double>();
            const double length = side.norm(), t = length > 0. ? std::clamp(to.dot(side) / (length * length), 0., 1.) : 0.;
            if (const double distance = (to - side * t).norm(); distance < out.distance) {
                out.distance   = distance;
                out.at         = at + t * length;
                out.before     = i;
                out.junction.p = junctions[i].p + (side * t).cast<coord_t>();
                out.junction.w = junctions[i].w + coord_t(t * double(junctions[i + 1].w - junctions[i].w));
            }
            at += length;
        }
        return out;
    };

    std::vector<std::pair<size_t, std::vector<Place>>> found;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (lines[i].is_closed || double(lines[i].getLength()) > max_line)
            continue;
        std::vector<Place> places;
        for (size_t loop = 0; loop < lines.size(); ++loop)
            if (loop_lengths[loop] > 0.) {
                const Place front = nearest(loop, lines[i].junctions.front().p, false), back = nearest(loop, lines[i].junctions.back().p, true);
                const Place &place = back.distance < front.distance ? back : front;
                const Point &end   = (place.from_back ? lines[i].junctions.back() : lines[i].junctions.front()).p;
                // Not across a gap or a corner outside the part.
                if (place.distance < width.nominal && diff_pl(Polylines{ Polyline(end, place.junction.p) }, areas).empty())
                    places.push_back(place);
            }
        if (! places.empty())
            found.emplace_back(i, std::move(places));
    }
    // A line between two loops leaves the place to those that have one loop only.
    std::stable_sort(found.begin(), found.end(), [](const auto &a, const auto &b) { return a.second.size() < b.second.size(); });
    std::map<size_t, std::vector<std::pair<size_t, Place>>> joined;
    for (const auto &[line, places] : found) {
        const Place *best = nullptr;
        size_t       used = 2;
        for (const Place &place : places) {
            const auto it = joined.find(place.loop);
            if (it != joined.end()) {
                // Both lines and the loop between them become one line, which must not be short.
                const auto  &[other, end] = it->second.front();
                const double around = std::abs(end.at - place.at), apart = std::min(around, loop_lengths[place.loop] - around);
                if (apart < width.nominal || apart + double(lines[line].getLength() + lines[other].getLength()) < max_line)
                    continue;
            }
            const size_t count = it == joined.end() ? 0 : it->second.size();
            if (count < used || (count < 2 && count == used && place.distance < best->distance)) {
                best = &place;
                used = count;
            }
        }
        if (best != nullptr)
            joined[best->loop].emplace_back(line, *best);
    }

    for (auto &[loop, ends] : joined) {
        std::sort(ends.begin(), ends.end(), [](const auto &a, const auto &b) { return a.second.at < b.second.at; });
        // Two lines go with the shorter way between them if it is short, as the foot of a letter does.
        if (loop_lengths[loop] - (ends.back().second.at - ends.front().second.at) < max_line)
            std::swap(ends.front(), ends.back());
        // A line up to its place on the loop.
        const auto line_to = [&lines](const std::pair<size_t, Place> &end) {
            std::vector<ExtrusionJunction> out = std::move(lines[end.first].junctions);
            if (! end.second.from_back)
                std::reverse(out.begin(), out.end());
            // One that runs there and back has its plastic from the loop now.
            if (out.front().p == out.back().p)
                out.erase(out.begin() + 1, out.end());
            for (ExtrusionJunction &junction : out)
                junction.perimeter_index = end.second.junction.perimeter_index;
            out.push_back(end.second.junction);
            return out;
        };
        const std::vector<ExtrusionJunction> around = std::move(lines[loop].junctions);
        const auto along = [&around](std::vector<ExtrusionJunction> &out, const Place &from, const Place &to) {
            // The last junction is where the first is, but may have another width.
            const size_t n = around.size() - 1, count = to.at > from.at ? to.before - from.before : to.before + n - from.before;
            for (size_t k = from.before + 1; k <= from.before + count; ++k) {
                if (k == n && around.back().w != around.front().w)
                    out.push_back(around.back());
                out.push_back(around[k % n]);
            }
            out.push_back(to.junction);
        };
        lines[loop].is_closed = false;
        std::vector<ExtrusionJunction> &wall = lines[loop].junctions;
        wall = line_to(ends.front());
        along(wall, ends.front().second, ends.back().second);
        if (ends.size() > 1) {
            std::vector<ExtrusionJunction> last = line_to(ends.back());
            wall.insert(wall.end(), last.rbegin() + 1, last.rend());
            ExtrusionLine &other = lines[ends.back().first];
            other.is_odd         = false;
            other.junctions      = { ends.back().second.junction };
            along(other.junctions, ends.back().second, ends.front().second);
            separate_steps(other.junctions);
        }
        separate_steps(wall);
    }
    lines.erase(std::remove_if(lines.begin(), lines.end(), [](const ExtrusionLine &line) { return line.junctions.empty(); }), lines.end());
}

// What a closed wall leaves open at its corners sharper than a right angle, as its line is round there and the areas are not.
void append_open_tips(const ExtrusionLine &wall, Polygons &out)
{
    // The last one repeats the first.
    const size_t n = wall.junctions.size() - 1;
    for (size_t i = 0; i < n; ++i) {
        const Point &corner = wall.junctions[i].p;
        // A wall has two junctions close to each other where its width changes.
        const auto   away   = [&](size_t step) {
            size_t at = (i + step) % n;
            while (at != i && (wall.junctions[at].p - corner).cast<double>().squaredNorm() < Slic3r::sqr(double(width_step())))
                at = (at + step) % n;
            return wall.junctions[at].p;
        };
        const Vec2d a = left_normal(away(n - 1), corner), b = left_normal(corner, away(1));
        if (a.dot(b) > -0.05)
            continue;
        const double radius = (cross2(a, b) > 0. ? -0.5 : 0.5) * wall.junctions[i].w;
        const Vec2d  middle = (a + b).normalized();
        const auto   at     = [&corner](const Vec2d &offset) { return Point(corner + offset.cast<coord_t>()); };
        Polygon     &tip    = out.emplace_back();
        tip.points = { at(a * radius), at(middle * (radius * std::min(2. / (a + b).norm(), 3.))), at(b * radius), at((b + middle).normalized() * radius),
                       at(middle * radius), at((a + middle).normalized() * radius) };
        tip.make_counter_clockwise();
    }
}

// Whether an area is so small that one loop may fill it.
bool is_small(const ExPolygon &area, const TangoWallsParams::Width &width) { return area.area() < 8. * Slic3r::sqr(double(width.nominal)); }

// Fills a small and compact hole with a loop.
void append_loops(const ExPolygon &hole, size_t depth, const TangoWallsParams::Width &width, VariableWidthLines &loops, ExPolygons &filled)
{
    // One narrower than a line is not worth the travel move.
    if (! is_small(hole, width) || offset_ex(hole, -0.5f * float(width.nominal)).empty())
        return;
    const float half = 0.5f * float(width.min);
    for (const ExPolygon &loop : offset_ex(hole, -half)) {
        ExPolygons   covered = offset_ex(loop, half);
        const double length  = loop.contour.length();
        const double wide    = area(covered) / length;
        // A longer or narrower hole is a strip, where one line is better.
        if (loop.holes.empty() && length < 11. * wide && wide > 0.8 * width.min && wide < width.max) {
            append_walls(loop, depth, Widths(loop, std::max(float(wide), float(width.min))), loops);
            append(filled, std::move(covered));
        }
    }
}

// Loops in the holes that the walls leave where parts cross: too small for infill and too compact for a line of gap fill.
void fill_holes(TangoWalls &walls, const TangoWallsParams &params)
{
    const size_t                 depth = params.wall_count > 1 ? 1 : 0;
    const TangoWallsParams::Width &width = depth > 0 ? params.inner : params.outer;
    Polygons                     open_areas, inner_tips;
    for (size_t d = 0; d < walls.walls.size(); ++d)
        for (const ExtrusionLine &line : walls.walls[d])
            if (line.is_closed)
                append_open_tips(line, d > 0 ? inner_tips : open_areas);
    append(open_areas, inner_tips);
    for (const ExPolygon &gap : walls.gaps)
        if (is_small(gap, width))
            append(open_areas, to_polygons(gap));
    for (const ExPolygon &room : walls.inner_area)
        if (is_small(room, width) && offset_ex(room, -0.5f * float(params.max_gap)).empty())
            append(open_areas, to_polygons(room));
    // A line of gap fill goes on up to the round end of a loop.
    walls.gaps = closing_ex(union_ex(union_ex(walls.gaps), union_ex(inner_tips)), scaled<float>(0.005));

    VariableWidthLines loops;
    ExPolygons         filled;
    // Across the slits between walls that nearly meet.
    for (const ExPolygon &hole : closing_ex(open_areas, 0.06f * float(width.nominal)))
        append_loops(hole, depth, width, loops, filled);
    if (! loops.empty()) {
        walls.gaps       = diff_ex(walls.gaps, filled);
        walls.inner_area = diff_ex(walls.inner_area, filled);
        walls.walls.resize(std::max(walls.walls.size(), depth + 1));
        append(walls.walls[depth], std::move(loops));
    }
}

TangoWalls generate_walls(const ExPolygons &outline, const TangoWallsParams &params)
{
    TangoWalls out;
    out.inner_area = outline;
    double view_length = 0.;
    for (size_t depth = 0; depth < params.wall_count && ! out.inner_area.empty(); ++depth) {
        const bool   outer = depth == 0;
        const int    left  = int(std::min(params.wall_count + params.later_walls - depth, max_sharing_walls));
        Sharing      sharing{ outer ? params.outer : params.inner, left, 0., 0. };
        const TangoWallsParams::Width &width = sharing.width;
        sharing.wall_count_preference = params.wall_count_preference;
        if (outer && left > 1) {
            // The inner walls take up the difference wherever they fit.
            sharing.loops        = 1;
            // A little more than the minimum, as rounding must not remove these walls.
            const double inner_min = 1.03 * params.inner.min + params.outer_wall_clearance;
            sharing.nominal_from = 2. * (width.nominal + inner_min);
            sharing.open_from    = std::max(2. * width.max, 2. * (width.min + inner_min));
            // Those of a larger nozzle fit later than the widest outer walls end. In between there is room for one line of gap fill.
            const double line      = 2. * inner_min - 1.03 * params.inner.min;
            const double line_from = std::max(2. * (1. + max_open_share) * width.max, 2. * width.min + line);
            if (params.max_gap > 0 && sharing.open_from > line_from) {
                sharing.line      = line;
                sharing.line_from = line_from;
                sharing.line_to   = std::max(sharing.open_from, sharing.nominal_from - 0.1 * params.inner.min);
            }
            // A little less than the maximum, as rounding must not make these walls give up.
            const double inner_loops = left - 1;
            const double inner_max   = std::max(0.98 * params.inner.max, double(params.inner.nominal));
            sharing.nominal_depth    = width.nominal + params.outer_wall_clearance + inner_loops * params.inner.nominal;
            sharing.widen_from = 2. * (width.nominal + params.outer_wall_clearance + inner_loops * inner_max);
            sharing.widen_to   = std::min(2. * sharing.nominal_depth + params.max_gap, sharing.widen_from + 2. * (width.max - width.nominal));
            if (sharing.widen_to <= sharing.widen_from)
                sharing.widen_to = 0.;
            sharing.pocket_to  = sharing.widen_from + 2. * (width.max - width.nominal);
        } else {
            sharing.nominal_depth = double(left) * width.nominal;
            sharing.pocket_to     = 2. * left * (1. + max_open_share) * width.max;
            sharing.open_from     = sharing.nominal_from = std::min(2. * sharing.nominal_depth + double(std::max(params.narrow_infill, params.max_gap)), sharing.pocket_to);
        }
        sharing.max_pocket_area = params.close_pockets ? params.min_infill_area : 0.;
        sharing.steady = outer && params.outer_wall_width == TangoOuterWallWidth::Steady;
        if (sharing.steady)
            sharing.max_open_joint = open_joint * Slic3r::sqr(double(width.nominal));

        if (outer)
            view_length = 1.5 * sharing.room_from();
        sharing.view_length = view_length;
        if (outer && params.outer_wall_width == TangoOuterWallWidth::Fixed) {
            // All that two nominal walls leave is for the inner walls and gap fill.
            sharing.width.max  = width.nominal;
            sharing.open_from  = sharing.nominal_from = 2. * width.nominal;
            sharing.widen_from = sharing.widen_to = sharing.pocket_to = sharing.line = 0.;
        }

        const float        half_nominal = 0.5f * float(width.nominal);
        // Two walls closer than this do not fit side by side.
        const float        half_min     = 0.5f * float(width.min) - float(SCALED_EPSILON);
        // Single lines go on where the outer walls end sharply. The gaps beside inner walls would be too thin to fill.
        const double       miter_limit  = outer ? 2. : corner_miter_limit;
        const ExPolygons   areas        = std::move(out.inner_area);
        ExPolygons         walled       = outer ? parts_with_loops(areas, params.outer) : areas;
        if (! outer && params.outer_wall_width == TangoOuterWallWidth::Fixed)
            walled = without_strips(areas, width);
        // A larger inner nozzle fills these with one line of gap fill.
        if (! outer && params.max_gap > 0 && params.inner.min > params.outer.nominal)
            walled.erase(std::remove_if(walled.begin(), walled.end(), [&width](const ExPolygon &area) { return suits_one_line(area, width); }), walled.end());
        VariableWidthLines lines;
        ExPolygons         covered, inside;
        for (const ExPolygon &area : walled) {
            if (std::optional<WidthField> field = WidthField::fit(area, sharing, true); ! field) {
                ExPolygons centerlines = without_narrow_loops(offset_ex(area, -half_nominal), half_min, float(width.nominal), ! outer);
                append(covered, offset_ex(centerlines, half_nominal + ClipperSafetyOffset, jtMiter, miter_limit));
                append(inside, offset_ex(centerlines, -half_nominal));
                for (const ExPolygon &centerline : centerlines)
                    append_walls(centerline, depth, Widths(centerline, float(width.nominal)), lines);
            } else {
                const auto centerlines_of = [half_min, outer, &width](const WidthField &field) {
                    const Widths offsets = field.widths.scaled(-0.5f);
                    return without_narrow_loops(variable_offset_inner_ex(field.area, offsets.arriving, DefaultMiterLimit, &offsets.leaving), half_min, float(width.nominal), ! outer);
                };
                ExPolygons centerlines = centerlines_of(*field);
                // Wider walls may leave no room for a loop in the narrowest part of a joint, which would split it.
                if (field->joints_filled && number_polygons(centerlines) > area.num_contours()) {
                    std::optional<WidthField> plain = WidthField::fit(area, sharing, false);
                    if (ExPolygons fewer = centerlines_of(*plain); number_polygons(fewer) < number_polygons(centerlines)) {
                        centerlines = std::move(fewer);
                        field       = std::move(plain);
                    }
                }
                VariableWidthLines walls;
                for (const ExPolygon &centerline : centerlines) {
                    const Widths widths = field->along(centerline);
                    const Widths outwards = widths.transformed([](float width) { return 0.5f * width + ClipperSafetyOffset; }), inwards = widths.scaled(-0.5f);
                    append(covered, variable_offset_outer_ex(centerline, outwards.arriving, miter_limit, &outwards.leaving));
                    append(inside, variable_offset_inner_ex(centerline, inwards.arriving, DefaultMiterLimit, &inwards.leaving));
                    append_walls(centerline, depth, widths.rounded(), walls);
                }
                for (ExtrusionLine &wall : walls)
                    finish_wall(wall, width.nominal);
                append(lines, std::move(walls));
            }
        }
        ExPolygons gaps = diff_ex(areas, covered);
        if (outer) {
            append_thin_walls(gaps, areas, covered, params, lines);
            join_short_lines(lines, width, areas);
        } else
            append(out.gaps, std::move(gaps));
        // Walls that meet leave slivers between them.
        const float sliver = 0.05f * float(width.nominal);
        out.inner_area = offset2_ex(inside, -sliver - float(outer ? params.outer_wall_clearance : 0), sliver);
        if (! lines.empty())
            out.walls.emplace_back(std::move(lines));
    }
    if (params.max_gap > 0 && params.later_walls == 0 && ! out.walls.empty())
        fill_holes(out, params);
    return out;
}

// A closed wall that others may join. The places on it are measured along its length, from its first junction.
struct Ring
{
    // The way around a wall that has joined this one, in place of a short stretch.
    struct Detour
    {
        double                         from, to;
        std::vector<ExtrusionJunction> way;
    };

    ExtrusionLine      *wall;
    std::vector<double> places;
    // With the walls that have joined it.
    double              total;
    std::vector<Detour> detours;

    explicit Ring(ExtrusionLine &line) : wall(&line), places(1, 0.)
    {
        for (size_t i = 1; i < line.size(); ++i)
            places.push_back(places.back() + (line.junctions[i].p - line.junctions[i - 1].p).cast<double>().norm());
        total = length();
    }

    double length() const { return places.back(); }
    // The way forward from one place to another.
    double ahead(double from, double to) const { return std::fmod(to - from + 2. * length(), length()); }

    ExtrusionJunction at(double place) const
    {
        place = ahead(0., place);
        const size_t             i = std::clamp<size_t>(std::upper_bound(places.begin(), places.end(), place) - places.begin(), 1, places.size() - 1);
        const ExtrusionJunction &a = wall->junctions[i - 1], &b = wall->junctions[i];
        const double             t = std::min(1., (place - places[i - 1]) / std::max(1., places[i] - places[i - 1]));
        return { Point(a.p + ((b.p - a.p).cast<double>() * t).cast<coord_t>()), a.w + coord_t(std::lround(t * double(b.w - a.w))), coord_t(a.perimeter_index) };
    }

    // Whether no other wall joins near a place.
    bool is_free(double place, double width) const
    {
        return std::none_of(detours.begin(), detours.end(), [&](const Detour &detour) {
            return ahead(detour.from - 1.5 * width, place) < ahead(detour.from, detour.to) + 3. * width; });
    }

    // The junctions from one place forward to another, or all the way around to the same one.
    std::vector<ExtrusionJunction> way(double from, double to)
    {
        std::sort(detours.begin(), detours.end(), [this, from](const Detour &a, const Detour &b) { return ahead(from, a.from) < ahead(from, b.from); });
        std::vector<ExtrusionJunction> out;
        const auto                     go_on = [this, &out, &from](double next) {
            const double begin = ahead(0., from), end = begin + ahead(from, next);
            out.push_back(at(from));
            // Two rounds, as the way may pass the first junction.
            for (const double round : { 0., length() })
                for (size_t i = 0; i < places.size(); ++i)
                    if (const double place = round + places[i]; place > begin + 1. && place < end - 1.)
                        out.push_back(wall->junctions[i]);
            out.push_back(at(next));
        };
        for (const Detour &detour : detours) {
            go_on(detour.from);
            append(out, detour.way);
            from = detour.to;
        }
        go_on(to);
        return out;
    }
};

// The sides of closed walls, and the wall and edge that each belongs to.
struct RingEdges
{
    std::vector<std::pair<size_t, size_t>> owners;
    coord_t                                widest = 0;
    AABBTreeLines::LinesDistancer<Line>    sides;

    explicit RingEdges(const std::vector<Ring> &rings)
    {
        Lines lines;
        for (size_t i = 0; i < rings.size(); ++i)
            for (size_t j = 1; j < rings[i].wall->size(); ++j) {
                lines.emplace_back(rings[i].wall->junctions[j - 1].p, rings[i].wall->junctions[j].p);
                owners.emplace_back(i, j - 1);
                widest = std::max(widest, rings[i].wall->junctions[j].w);
            }
        sides = AABBTreeLines::LinesDistancer<Line>(std::move(lines));
    }
};

std::vector<Ring> closed_inner_walls(std::vector<VariableWidthLines> &walls)
{
    std::vector<Ring> rings;
    for (VariableWidthLines &lines : walls)
        for (ExtrusionLine &line : lines)
            if (line.is_closed && line.inset_idx > 0 && line.size() > 3)
                rings.emplace_back(line);
    return rings;
}

// Where a wall can join another one beside it: the place on each of them, and whether they run in opposite directions there.
struct Joint
{
    size_t  host;
    double  place;
    double  host_place = 0.;
    bool    opposite   = false;
    coord_t width      = 0;
};

// Finds a joint with a longer wall where both run along each other, as far from the next corner as possible.
std::optional<Joint> find_joint(const std::vector<Ring> &rings, size_t idx, const RingEdges &edges)
{
    const Ring                          &ring = rings[idx];
    std::vector<std::pair<long, double>> places;
    for (size_t i = 1; i < ring.places.size(); ++i) {
        const double begin = ring.places[i - 1], edge = ring.places[i] - begin;
        const int    cuts  = std::max(1, int(2. * edge / double(ring.wall->junctions[i].w)) | 1);
        for (int cut = 0; cut < cuts; ++cut) {
            const double at = edge * (cut + 0.5) / cuts;
            // In steps, so that noise does not make the place jump from layer to layer.
            places.emplace_back(-std::lround(std::min(at, edge - at) / scaled<double>(0.05)), begin + at);
        }
    }
    std::stable_sort(places.begin(), places.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
    const auto distance = [](const Point &a, const Point &b) { return (b - a).cast<double>().norm(); };
    for (const auto &[order, place] : places) {
        const ExtrusionJunction here = ring.at(place);
        Joint                   joint{ rings.size(), place };
        double                  least = std::numeric_limits<double>::max();
        for (const size_t line : edges.sides.all_lines_in_radius(here.p, 0.55 * double(here.w + edges.widest)))
            if (const auto [other, edge] = edges.owners[line]; other > idx) {
                Point nearest;
                if (const double off = std::sqrt(edges.sides.get_line(line).distance_to_squared(here.p, &nearest)); off < least) {
                    least            = off;
                    joint.host       = other;
                    joint.host_place = rings[other].places[edge] + distance(edges.sides.get_line(line).a, nearest);
                }
            }
        if (joint.host == rings.size())
            continue;
        const Ring  &host  = rings[joint.host];
        const double touch = 0.5 * double(here.w + host.at(joint.host_place).w), half = 0.5 * touch;
        if (least > 1.1 * touch || ! ring.is_free(place, touch) || ! host.is_free(joint.host_place, touch))
            continue;
        // The longer wall still starts where it did, as the walls beside it start close to there.
        if (std::min(joint.host_place, host.length() - joint.host_place) < touch)
            continue;
        const Point  a = ring.at(place - half).p, b = ring.at(place + half).p, c = host.at(joint.host_place - half).p, d = host.at(joint.host_place + half).p;
        const double along = distance(a, c) + distance(b, d), against = distance(a, d) + distance(b, c);
        // The longer wall has to be straight there, as another one may lie on its other side, and the short one not too bent.
        if (distance(a, b) < 0.6 * touch || distance(c, d) < 0.9 * touch || std::min(along, against) > 2.5 * touch)
            continue;
        joint.opposite = against < along;
        joint.width    = coord_t(std::lround(touch));
        return joint;
    }
    return std::nullopt;
}

using Junctions = std::vector<ExtrusionJunction>;

double length_of(const Junctions &line)
{
    double out = 0.;
    for (size_t i = 1; i < line.size(); ++i)
        out += (line[i].p - line[i - 1].p).cast<double>().norm();
    return out;
}

// Where a wall steps to the side to change its width, or leaves its way for a spike, and then goes on in the same direction.
std::vector<Ring::Detour> find_steps(const Ring &ring)
{
    std::vector<Ring::Detour> steps;
    const Junctions          &junctions = ring.wall->junctions;
    const size_t              edges     = junctions.size() - 1;
    const auto                direction = [&ring](double from, double to) { return Vec2d((ring.at(to).p - ring.at(from).p).cast<double>().normalized()); };
    for (size_t i = 0; i < edges; ++i) {
        const double from = ring.places[i], width = double(junctions[i].w), reach = slant_share * width;
        if (ring.length() < 8. * width)
            continue;
        for (size_t j = i + 1; j < i + edges; ++j) {
            const double to = ring.places[j % edges] + (j >= edges ? ring.length() : 0.), way = to - from;
            if (way > 2. * step_share * width)
                break;
            const Vec2d before = direction(from - 0.5 * width, from), after = direction(to, to + 0.5 * width);
            if (way < 1. || before.dot(after) < curve_cos)
                continue;
            const double across = (ring.at(to).p - ring.at(from).p).cast<double>().norm();
            if (across > 0.6 * way) {
                const Vec2d aside = direction(from, to);
                // Both turns are sharp and undo each other. A longer step than the widths account for is one of the part.
                if (way > step_share * width || cross2(before, aside) * cross2(aside, after) >= 0. || before.dot(aside) > curve_cos || aside.dot(after) > curve_cos ||
                    way > double(ring.wall->inset_idx) * std::abs(double(ring.at(from - reach).w - ring.at(to + reach).w)))
                    continue;
            }
            const Ring::Detour step{ ring.ahead(0., from - reach), ring.ahead(0., to + reach), {} };
            if (std::all_of(steps.begin(), steps.end(), [&ring, &step](const Ring::Detour &other) {
                    return ring.ahead(other.from, step.from) >= ring.ahead(other.from, other.to) && ring.ahead(step.from, other.from) >= ring.ahead(step.from, step.to); }))
                steps.push_back(step);
            break;
        }
    }
    return steps;
}

// Gives a wall the way that it takes with its detours.
void take_way(Ring &ring, double start)
{
    Junctions way = ring.way(start, start);
    // The width may change where a wall starts.
    if (start == 0.)
        way.back() = ring.wall->junctions.back();
    way.erase(std::unique(way.begin(), way.end(), [](const ExtrusionJunction &a, const ExtrusionJunction &b) { return a.p == b.p && a.w == b.w; }), way.end());
    separate_steps(way);
    ring.wall->junctions = std::move(way);
}

// Ends a line at a distance from its start. Returns the rest of it, which starts there.
Junctions split(Junctions &line, double distance)
{
    const auto edge = [&line](size_t i) { return (line[i].p - line[i - 1].p).cast<double>().norm(); };
    size_t     i    = 1;
    for (; distance > edge(i) && i + 1 < line.size(); ++i)
        distance -= edge(i);
    const ExtrusionJunction a = line[i - 1], b = line[i];
    const double            t = std::clamp(distance / std::max(1., edge(i)), 0., 1.);
    const ExtrusionJunction here(Point(a.p + ((b.p - a.p).cast<double>() * t).cast<coord_t>()), coord_t(a.w + std::lround(t * double(b.w - a.w))), coord_t(a.perimeter_index));
    Junctions               rest(line.begin() + i, line.end());
    rest.insert(rest.begin(), here);
    line.erase(line.begin() + i, line.end());
    line.push_back(here);
    return rest;
}

// Where two inner walls, or both sides of one, are too close to print side by side: the nearest points of both.
struct Pinch
{
    double distance;
    double width;
    Point  a, b;
};

std::vector<Pinch> find_pinches(const std::vector<Ring> &rings)
{
    const RingEdges    edges(rings);
    std::vector<Pinch> found;
    const auto         width_of = [&](size_t edge) {
        const auto [ring, i] = edges.owners[edge];
        return 0.5 * double(rings[ring].wall->junctions[i].w + rings[ring].wall->junctions[i + 1].w); };
    for (size_t i = 0; i < edges.owners.size(); ++i) {
        const Line      &side = edges.sides.get_line(i);
        const double     width = width_of(i);
        const int        cuts  = 1 + int(side.length() / width);
        std::set<size_t> nearby;
        for (int cut = 0; cut <= cuts; ++cut)
            for (const size_t j : edges.sides.all_lines_in_radius(side.a + (side.vector().cast<double>() * (double(cut) / cuts)).cast<coord_t>(), 0.5 * width + pinch_share * double(edges.widest)))
                if (j > i)
                    nearby.insert(j);
        for (const size_t j : nearby) {
            const Line &other = edges.sides.get_line(j);
            Pinch       pinch{ std::numeric_limits<double>::max(), 0.5 * (width + width_of(j)) };
            const auto  add   = [&pinch](const Point &a, const Point &b) {
                if (const double distance = (b - a).cast<double>().norm(); distance < pinch.distance)
                    pinch = { distance, pinch.width, a, b }; };
            Point point;
            if (side.intersection(other, &point))
                add(point, point);
            for (const Point &end : { side.a, side.b }) {
                other.distance_to_squared(end, &point);
                add(end, point);
            }
            for (const Point &end : { other.a, other.b }) {
                side.distance_to_squared(end, &point);
                add(point, end);
            }
            if (pinch.distance > pinch_share * pinch.width)
                continue;
            const Ring  &ring_a = rings[edges.owners[i].first], &ring_b = rings[edges.owners[j].first];
            const double a = ring_a.places[edges.owners[i].second] + (pinch.a - side.a).cast<double>().norm();
            const double b = ring_b.places[edges.owners[j].second] + (pinch.b - other.a).cast<double>().norm();
            if (&ring_a == &ring_b && std::min(ring_a.ahead(a, b), ring_a.ahead(b, a)) < 3. * pinch.width)
                continue;
            // Towards the point of a sharp corner its sides get closer.
            const double step  = 0.6 * pinch.width;
            const auto   apart = [&](double from, double to) {
                return (ring_b.at(b + to).p - ring_a.at(a + from).p).cast<double>().norm() > pinch.distance - 0.02 * pinch.width; };
            if (apart(-step, -step) && apart(-step, step) && apart(step, -step) && apart(step, step))
                found.push_back(pinch);
        }
    }
    std::stable_sort(found.begin(), found.end(), [](const Pinch &a, const Pinch &b) { return a.distance < b.distance; });
    std::vector<Pinch> out;
    for (const Pinch &pinch : found)
        if (std::none_of(out.begin(), out.end(), [&pinch](const Pinch &other) { return (other.a - pinch.a).cast<double>().norm() < 0.5 * pinch.width; }))
            out.push_back(pinch);
    return out;
}

// Opens the walls at a pinch and joins them to one line that runs through it. The other two ends stop beside that line.
// Returns whether it did, as there may be too little left of a wall.
bool join_at(VariableWidthLines &lines, const Pinch &pinch)
{
    const double width = pinch.width;
    // Which walls are there now, as they may have been joined elsewhere, and how far along them.
    std::vector<std::pair<size_t, double>> places;
    for (const Point &point : { pinch.a, pinch.b })
        for (size_t i = 0; i < lines.size(); ++i) {
            const Junctions &junctions = lines[i].junctions;
            const double     length    = length_of(junctions);
            double           start     = 0.;
            for (size_t j = 1; j < junctions.size(); ++j) {
                const Line   side(junctions[j - 1].p, junctions[j].p);
                const double place = start + (point - side.a).cast<double>().norm();
                const auto   same  = [&](const std::pair<size_t, double> &found) {
                    const double between = std::abs(found.second - place);
                    return found.first == i && (between < width || (lines[i].is_closed && length - between < width)); };
                if (side.distance_to(point) < SCALED_EPSILON && std::none_of(places.begin(), places.end(), same))
                    places.emplace_back(i, place);
                start += side.length();
            }
        }
    if (places.size() != 2)
        return false;
    std::sort(places.begin(), places.end());

    // The parts of the walls between the cuts.
    std::vector<Junctions> parts;
    for (size_t k = 0; k < 2;) {
        const size_t idx = places[k].first, first = parts.size();
        Junctions    line = lines[idx].junctions;
        for (double cut = 0.; k < 2 && places[k].first == idx; cut = places[k++].second) {
            Junctions rest = split(line, places[k].second - cut);
            parts.push_back(std::move(line));
            line = std::move(rest);
        }
        if (lines[idx].is_closed) {
            // The last one goes on with the first, maybe with another width.
            Junctions &start = parts[first];
            line.insert(line.end(), start.begin() + (line.back().w == start.front().w ? 1 : 0), start.end());
            start = std::move(line);
        } else
            parts.push_back(std::move(line));
    }

    // The ends of the parts at the pinch, with points along the first three widths.
    struct End
    {
        size_t part;
        bool   back;
        Points way;
    };
    const double     step   = 0.05 * width;
    const Point      middle = (pinch.a + pinch.b) / 2;
    std::vector<End> ends;
    for (size_t i = 0; i < parts.size(); ++i)
        for (const bool back : { false, true })
            if (((back ? parts[i].back() : parts[i].front()).p - middle).cast<double>().norm() < 0.5 * pinch.distance + SCALED_EPSILON) {
                Junctions part = parts[i];
                if (length_of(part) < 7. * width)
                    return false;
                if (back)
                    std::reverse(part.begin(), part.end());
                split(part, 3. * width);
                Polyline way;
                for (const ExtrusionJunction &junction : part)
                    way.append(junction.p);
                ends.push_back({ i, back, way.equally_spaced_points(step) });
            }
    if (ends.size() != 4)
        return false;
    // The two of different parts that run on straightest are joined.
    const auto            direction = [&middle](const End &end) { return Vec2d((end.way[20] - middle).cast<double>().normalized()); };
    std::array<size_t, 4> best{};
    double                least = 2.;
    for (std::array<size_t, 4> order : { std::array<size_t, 4>{ 0, 1, 2, 3 }, { 0, 2, 1, 3 }, { 0, 3, 1, 2 }, { 1, 2, 0, 3 }, { 1, 3, 0, 2 }, { 2, 3, 0, 1 } })
        if (const double cos = direction(ends[order[0]]).dot(direction(ends[order[1]])); ends[order[0]].part != ends[order[1]].part && cos < least) {
            least = cos;
            best  = order;
        }
    const End &from = ends[best[0]], &to = ends[best[1]];
    // The joined line slants from one to the other, as a turn in the middle would leave a hook.
    const long slant = std::lround(slant_share * width / step);
    Points     through(from.way.rbegin(), from.way.rend() - slant);
    through.insert(through.end(), to.way.begin() + slant, to.way.end());
    const Lines joined = Polyline(through).lines();
    for (const size_t i : { best[2], best[3] }) {
        const Points &way    = ends[i].way;
        const auto    beside = std::find_if(way.begin(), way.end(), [&](const Point &point) {
            return std::all_of(joined.begin(), joined.end(), [&](const Line &line) { return line.distance_to(point) > beside_share * width; }); });
        if (beside == way.end())
            return false;
        if (const double distance = step * double(beside - way.begin()); distance > 0.) {
            Junctions &part = parts[ends[i].part];
            if (ends[i].back)
                split(part, length_of(part) - distance);
            else
                part = split(part, distance);
        }
    }
    Junctions &line = parts[from.part], &rest = parts[to.part];
    if (! from.back)
        std::reverse(line.begin(), line.end());
    if (to.back)
        std::reverse(rest.begin(), rest.end());
    split(line, length_of(line) - double(slant) * step);
    append(line, split(rest, double(slant) * step));
    parts.erase(parts.begin() + to.part);

    const size_t depth = std::min(lines[places[0].first].inset_idx, lines[places[1].first].inset_idx);
    lines.erase(lines.begin() + places[1].first);
    if (places[0].first != places[1].first)
        lines.erase(lines.begin() + places[0].first);
    for (Junctions &part : parts) {
        separate_steps(part);
        lines.emplace_back(depth, false);
        lines.back().junctions = std::move(part);
    }
    return true;
}

// Shapes the corners of the walls around the inner corners of an outline.
class CornerShaper
{
public:
    CornerShaper(std::vector<VariableWidthLines> &walls, const ExPolygons &outline, const TangoCorners &corners)
        : m_outline(to_lines(outline)), m_corners(corners)
    {
        for (VariableWidthLines &lines : walls)
            for (ExtrusionLine &line : lines)
                if (line.size() > 2)
                    m_paths.push_back(make_path(line));
        for (Path &path : m_paths)
            collect(path);
    }

    void shape(std::vector<VariableWidthLines> &walls, ExPolygons &inner_area, ExPolygons &gaps, const TangoWallsParams &params)
    {
        ExPolygons freed;
        for (auto &[corner, bends] : m_bends) {
            std::sort(bends.begin(), bends.end(), [](const Bend &a, const Bend &b) { return a.depth < b.depth; });
            if (! shape_together(m_outline.get_line(corner).b, bends, inner_area, freed) && m_corners.type != TangoCornerType::Auto)
                shape_apart(corner, bends);
        }
        for (Path &path : m_paths)
            fit(path);
        Polygons           bent;
        VariableWidthLines loops;
        const ExPolygons   old_freed = std::move(freed), old_gaps = std::move(gaps);
        for (int shrinks = 4;; --shrinks) {
            freed = old_freed;
            gaps  = old_gaps;
            loops.clear();
            bent.clear();
            std::vector<Tip> tips;
            for (Path &path : m_paths)
                replace(path, tips, bent);
            if (bent.empty())
                return;
            cut_gaps(gaps, bent);
            if (tips.empty() || ! shrink_curves(tips, close_holes(tips, freed, inner_area, gaps, loops, params), 0.5f * float(params.inner.min), shrinks > 0))
                break;
        }
        if (! freed.empty()) {
            take_gaps(freed, gaps);
            append(freed, std::move(inner_area));
            inner_area = diff_ex(freed, bent);
        }
        if (! loops.empty()) {
            walls.resize(std::max<size_t>(walls.size(), 2));
            append(walls[1], std::move(loops));
        }
    }

private:
    // Rounded corners would not get faster with more points than this allows.
    static constexpr double min_resolution = 0.005;
    // Nor with pieces shorter than this.
    static double min_segment() { return scaled<double>(0.15); }
    // Corners that a curve would move less than this stay as they are.
    static double min_change() { return scaled<double>(0.01); }

    // The junctions of a wall at one place, with the widths before and after it.
    struct Vertex
    {
        Point              p;
        double             before, after;
        size_t             first, last;
        // Of the curve around it, if there is one.
        double             radius   = 0.;
        TangoCornerType type     = TangoCornerType::Sharp;
        // Whether infill or gap fill has to close what the curve leaves.
        bool               apart    = false;
        bool               skipped  = false;
        // Of the outline.
        size_t             corner   = 0;
    };
    struct Path
    {
        ExtrusionLine                 *line;
        std::vector<ExtrusionJunction> sharp;
        std::vector<Vertex>            vertices;

        size_t size() const { return vertices.size(); }
        bool   has_corner(size_t i) const { return line->is_closed || (i > 0 && i + 1 < size()); }
        size_t next(size_t i, bool forward) const { return (i + (forward ? 1 : size() - 1)) % size(); }
        Vec2d  vector(size_t from, size_t to) const { return (vertices[to].p - vertices[from].p).cast<double>(); }
    };
    // What a wall fills around a corner of the outline with a sharp turn, but not with a curve.
    struct Tip
    {
        size_t  corner;
        Polygon area;
    };
    // Where a wall turns around a corner of the outline.
    struct Bend
    {
        Path  *path;
        size_t vertex;
        Vec2d  in, on;
        // The straight stretches beside it.
        double in_length, on_length;
        // From the corner to the straight stretches: the mean of both, and the smaller one.
        double depth, least_depth;
        double width;
        // Whether the wall is the same on both sides, and the outline turns as it does.
        bool   regular;

        double half_turn() const { return 0.5 * std::acos(std::clamp(in.dot(on), -1., 1.)); }
    };

    static Path make_path(ExtrusionLine &line)
    {
        Path         path{ &line, line.junctions, {} };
        const double same = scaled<double>(0.001);
        for (size_t i = 0; i < line.size(); ++i) {
            const ExtrusionJunction &junction = line.junctions[i];
            if (! path.vertices.empty() && (junction.p - path.vertices.back().p).cast<double>().norm() < same) {
                path.vertices.back().after = double(junction.w);
                path.vertices.back().last  = i;
            } else
                path.vertices.push_back({ junction.p, double(junction.w), double(junction.w), i, i });
        }
        // A closed wall ends where it starts.
        if (line.is_closed && path.size() > 1) {
            path.vertices.front().before = path.vertices.back().before;
            path.vertices.pop_back();
        }
        return path;
    }

    // The length of the straight stretch beside a vertex, and the one at its end.
    static std::pair<double, size_t> straight(const Path &path, size_t vertex, bool forward)
    {
        const Vec2d direction = path.vector(vertex, path.next(vertex, forward)).normalized();
        double      length    = 0.;
        for (size_t i = vertex, count = 0; count < path.size(); ++count) {
            const size_t next = path.next(i, forward);
            const Vec2d  edge = path.vector(i, next);
            if (edge.normalized().dot(direction) < 0.9999)
                return { length, i };
            length += edge.norm();
            i = next;
            if (! path.has_corner(i))
                return { length, i };
        }
        return { length, vertex };
    }

    void collect(Path &path)
    {
        if (path.size() < 3)
            return;
        for (size_t i = 0; i < path.size(); ++i) {
            if (! path.has_corner(i))
                continue;
            const Vertex &here = path.vertices[i];
            Bend          bend{ &path, i, -path.vector(i, path.next(i, false)).normalized(), path.vector(i, path.next(i, true)).normalized() };
            if (const double cos = bend.in.dot(bend.on); cos > 0.985 || cos < -0.99)
                continue;
            const double turn = cross2(bend.in, bend.on) > 0. ? 1. : -1.;
            double       from_in, from_on;
            const auto   turns_around = [&](const Vec2d &place, size_t idx, size_t &corner) {
                const Line &side = m_outline.get_line(idx);
                corner = (place - side.b.cast<double>()).squaredNorm() < (place - side.a.cast<double>()).squaredNorm() ? idx : previous(idx);
                const Vec2d back = m_outline.get_line(corner).b.cast<double>() - here.p.cast<double>();
                from_in = turn * cross2(bend.in, back);
                from_on = turn * cross2(bend.on, back);
                return std::min(from_in, from_on) > 0.;
            };
            size_t corner;
            // The nearest point of the outline is the corner, unless another side of a thin part is as near.
            const auto [distance, nearest_idx, nearest] = m_outline.distance_from_lines_extra<false>(here.p);
            if (! turns_around(nearest, nearest_idx, corner)) {
                // The outline is on the left of a closed wall.
                if (! path.line->is_closed || turn < 0.)
                    continue;
                const double reach = 3. * double(path.line->inset_idx + 1) * std::max(here.before, here.after);
                const auto   hits  = m_outline.intersections_with_line<true>(Line(here.p, here.p + ((bend.on - bend.in).normalized() * reach).cast<coord_t>()));
                if (hits.empty() || ! turns_around(hits.front().first.cast<double>(), hits.front().second, corner))
                    continue;
            }
            bend.depth       = 0.5 * (from_in + from_on);
            bend.least_depth = std::min(from_in, from_on);
            bend.width       = here.before;
            bend.regular     = here.before == here.after && std::abs(from_in - from_on) < scaled<double>(0.02) && same_turn(bend, corner);
            bend.in_length   = straight(path, i, false).first;
            bend.on_length   = straight(path, i, true).first;
            m_bends[corner].push_back(bend);
        }
    }

    // The line of the outline that ends where another one starts.
    size_t previous(size_t idx) const
    {
        if (idx > 0 && m_outline.get_line(idx - 1).b == m_outline.get_line(idx).a)
            return idx - 1;
        while (idx + 1 < m_outline.get_lines().size() && m_outline.get_line(idx).b == m_outline.get_line(idx + 1).a)
            ++idx;
        return idx;
    }
    size_t next(size_t idx) const
    {
        if (idx + 1 < m_outline.get_lines().size() && m_outline.get_line(idx).b == m_outline.get_line(idx + 1).a)
            return idx + 1;
        while (idx > 0 && m_outline.get_line(idx - 1).b == m_outline.get_line(idx).a)
            --idx;
        return idx;
    }

    bool same_turn(const Bend &bend, size_t corner) const
    {
        const Vec2d in = m_outline.get_line(corner).vector().cast<double>().normalized(), on = m_outline.get_line(next(corner)).vector().cast<double>().normalized();
        const auto  same = [](const Vec2d &a, const Vec2d &b) { return a.dot(b) > 0.999; };
        return (same(in, bend.in) && same(on, bend.on)) || (same(in, -bend.on) && same(on, -bend.in));
    }

    // The corners of the polygon around a curve. More of them than this would be dropped from the G-code, each at its own place.
    int corner_count(TangoCornerType type, double radius, double turn) const
    {
        if (type != TangoCornerType::Round)
            return type == TangoCornerType::Chamfer ? 2 : 1;
        const double sagitta = 1.1 * scaled<double>(std::max(min_resolution, m_corners.resolution));
        const int    shortest = int(turn * radius / min_segment());
        return sagitta >= radius ? 2 : std::max(2, std::min(shortest, int(turn / std::acos(1. - sagitta / radius))));
    }

    // They start beside the edge that arrives.
    std::vector<Vec2d> curve(const Vec2d &corner, const Vec2d &in, const Vec2d &on, double radius, TangoCornerType type) const
    {
        const double       turn   = std::atan2(cross2(in, on), in.dot(on)), side = turn > 0. ? 1. : -1.;
        const int          count  = corner_count(type, radius, std::abs(turn));
        const Vec2d        center = corner + (on - in).normalized() * (radius / std::cos(0.5 * turn));
        const Vec2d        out    = Vec2d(in.y(), -in.x()) * side * radius / std::cos(0.5 * turn / count);
        std::vector<Vec2d> points;
        for (int i = 0; i < count; ++i)
            points.push_back(center + Eigen::Rotation2Dd(turn * (i + 0.5) / count) * out);
        return points;
    }

    // Shapes all the walls around a corner that has infill behind them, if all of them turn there, one beside the other.
    bool shape_together(const Point &corner, std::vector<Bend> &bends, const ExPolygons &inner_area, ExPolygons &freed)
    {
        double reach = 0.;
        for (const Bend &bend : bends) {
            if (! bend.regular || std::abs(bend.depth - 0.5 * bend.width - reach) > 0.1 * bend.width)
                return false;
            reach = bend.depth + 0.5 * bend.width;
        }
        const Bend  &last    = bends.back();
        const double half    = last.half_turn();
        const Vec2d  inwards = (last.in - last.on).normalized();
        // Around the corner of the outline, or that of the outer wall.
        const double inner_radius = m_corners.outer_walls ? 0. : bends.front().depth;
        const size_t first        = m_corners.outer_walls ? 0 : 1;
        if (first == bends.size() || (reach - inner_radius) * (1. / std::cos(half) - 1.) < min_change())
            return true;
        for (size_t i = first; i < bends.size(); ++i)
            if ((bends[i].depth - inner_radius) * std::tan(half) > std::min(bends[i].in_length, bends[i].on_length) + SCALED_EPSILON)
                return false;
        // Between thin parts there would be a hole, and where narrow strips of infill meet a tiny loop.
        const double room  = reach + (m_corners.type == TangoCornerType::Auto ? std::max(last.width, m_corners.infill_depth) : last.width);
        const double side  = cross2(last.in, last.on) > 0. ? 1. : -1.;
        const auto   point = [&](const Vec2d &direction, double length) { return Point((corner.cast<double>() + direction * length).cast<coord_t>()); };
        for (const Point &behind : { point(Vec2d(last.in.y(), -last.in.x()) * side, room), point(inwards, room / std::cos(half)), point(Vec2d(last.on.y(), -last.on.x()) * side, room) })
            if (std::none_of(inner_area.begin(), inner_area.end(), [&behind](const ExPolygon &area) { return area.contains(behind); }))
                return false;

        const TangoCornerType type = m_corners.type == TangoCornerType::Auto ? TangoCornerType::Round : m_corners.type;
        for (size_t i = first; i < bends.size(); ++i) {
            Vertex &vertex = bends[i].path->vertices[bends[i].vertex];
            vertex.radius  = bends[i].depth - inner_radius;
            vertex.type    = type;
        }
        const Vec2d tip = corner.cast<double>() + inwards * (reach / std::cos(half));
        Polygon     beside;
        for (const Vec2d &on_curve : curve(tip, last.in, last.on, reach - inner_radius, type))
            beside.points.push_back(on_curve.cast<coord_t>());
        beside.points.push_back(tip.cast<coord_t>());
        beside.make_counter_clockwise();
        append(freed, offset_ex(ExPolygon(beside), scaled<float>(0.005)));
        return true;
    }

    // Shapes each wall around a corner by its own distance to it.
    void shape_apart(size_t corner, std::vector<Bend> &bends)
    {
        const auto   is_outer     = [](const Bend &bend) { return bend.path->line->inset_idx == 0; };
        const double inner_radius = ! m_corners.outer_walls && is_outer(bends.front()) ? bends.front().depth : 0.;
        for (const Bend &bend : bends) {
            const double radius = bend.least_depth - inner_radius;
            if ((is_outer(bend) && ! m_corners.outer_walls) || radius * (1. / std::cos(bend.half_turn()) - 1.) < min_change())
                continue;
            Vertex &vertex = bend.path->vertices[bend.vertex];
            vertex.radius  = radius;
            vertex.type    = m_corners.type;
            vertex.apart   = true;
            vertex.corner  = corner;
        }
    }

    static double tangent(const Path &path, size_t i)
    {
        const Vec2d in = -path.vector(i, path.next(i, false)).normalized(), on = path.vector(i, path.next(i, true)).normalized();
        return path.vertices[i].radius * std::tan(0.5 * std::acos(std::clamp(in.dot(on), -1., 1.)));
    }

    // Makes the curves of a wall smaller where the straight stretches are too short for them.
    static void fit(Path &path)
    {
        std::vector<double> factors(path.size(), 1.);
        for (size_t i = 0; i < path.size(); ++i)
            if (path.vertices[i].radius > 0.)
                for (const bool forward : { false, true }) {
                    const auto [length, end] = straight(path, i, forward);
                    const double taken = tangent(path, i) + (path.vertices[end].radius > 0. ? tangent(path, end) : 0.);
                    if (taken > length + SCALED_EPSILON)
                        factors[i] = std::min(factors[i], length / taken);
                }
        for (size_t i = 0; i < path.size(); ++i)
            path.vertices[i].radius *= factors[i];
    }

    // What a wall fills around a corner, for so long as a curve would be beside it.
    static Polygon tip(const Vertex &here, const Vec2d &in, const Vec2d &on, double length)
    {
        const Vec2d  corner = here.p.cast<double>(), start = corner - in * length, end = corner + on * length;
        const double turn   = cross2(in, on), side = turn > 0. ? 1. : -1.;
        const Vec2d  beside_in = Vec2d(in.y(), -in.x()) * (side * 0.5 * here.before), beside_on = Vec2d(on.y(), -on.x()) * (side * 0.5 * here.after);
        const double beyond = std::clamp(cross2(beside_on - beside_in, on) / turn, -length, 6. * std::max(here.before, here.after));
        Polygon      out;
        for (const Vec2d &point : { Vec2d(start - beside_in), Vec2d(start + beside_in), Vec2d(corner + beside_in + in * beyond), Vec2d(end + beside_on), Vec2d(end - beside_on), Vec2d(corner - beside_in - in * std::min(beyond, length)) })
            out.points.push_back(point.cast<coord_t>());
        out.make_counter_clockwise();
        return out;
    }

    void replace(Path &path, std::vector<Tip> &tips, Polygons &bent) const
    {
        path.line->junctions = path.sharp;
        if (std::none_of(path.vertices.begin(), path.vertices.end(), [](const Vertex &vertex) { return vertex.radius > 0.; }))
            return;
        for (Vertex &vertex : path.vertices)
            vertex.skipped = false;
        std::vector<std::vector<Vec2d>> curves(path.size());
        for (size_t i = 0; i < path.size(); ++i)
            if (const Vertex &here = path.vertices[i]; here.radius > 0.) {
                const Vec2d  corner = here.p.cast<double>(), in = -path.vector(i, path.next(i, false)).normalized(), on = path.vector(i, path.next(i, true)).normalized();
                const double length = tangent(path, i);
                curves[i] = curve(corner, in, on, here.radius, here.type);
                for (const bool forward : { false, true })
                    for (size_t j = path.next(i, forward), end = straight(path, i, forward).second; j != end && path.vector(i, j).norm() < length; j = path.next(j, forward))
                        path.vertices[j].skipped = true;
                if (here.apart)
                    tips.push_back({ here.corner, tip(here, in, on, length) });
                Polyline around(Points{ (corner - in * length).cast<coord_t>() });
                for (const Vec2d &point : curves[i])
                    around.points.push_back(point.cast<coord_t>());
                around.points.push_back((corner + on * length).cast<coord_t>());
                around.remove_duplicate_points();
                append(bent, offset(around, 0.5f * float(std::min(here.before, here.after)) - scaled<float>(0.01), jtMiter, 3., etOpenButt));
            }

        const std::vector<ExtrusionJunction> &old = path.sharp;
        std::vector<ExtrusionJunction>        junctions;
        const auto                            add = [&](const Vec2d &point, double width) { junctions.emplace_back(point.cast<coord_t>(), coord_t(width), coord_t(path.line->inset_idx)); };
        const auto                            add_part = [&](size_t i, bool arriving, bool leaving) {
            const Vertex             &here   = path.vertices[i];
            const std::vector<Vec2d> &points = curves[i];
            // The curve gets the smaller width, as it is too close to the corner for the other one.
            const size_t change = here.before == here.after ? points.size() / 2 : here.before > here.after ? 0 : points.size() - 1;
            if (arriving)
                for (size_t j = 0; j <= change; ++j)
                    add(points[j], here.before);
            if (leaving)
                for (size_t j = change; j < points.size(); ++j)
                    add(points[j], here.after);
        };
        for (size_t i = 0; i < path.size(); ++i) {
            const Vertex &here = path.vertices[i];
            if (! curves[i].empty())
                // A closed wall starts and ends on the curve.
                add_part(i, i > 0 || ! path.line->is_closed, true);
            else if (! here.skipped)
                junctions.insert(junctions.end(), old.begin() + here.first, old.begin() + here.last + 1);
        }
        if (path.line->is_closed) {
            const Vertex &start = path.vertices.front();
            if (! curves.front().empty())
                add_part(0, true, false);
            else if (start.skipped)
                junctions.push_back(junctions.front());
            else
                junctions.push_back(old.back());
        }
        junctions.erase(std::unique(junctions.begin(), junctions.end(), [](const ExtrusionJunction &a, const ExtrusionJunction &b) { return a.p == b.p && a.w == b.w; }), junctions.end());
        separate_steps(junctions);
        path.line->junctions = std::move(junctions);
    }

    // Makes the curves smaller around the holes that would get a line of gap fill. Returns whether there are any.
    bool shrink_curves(const std::vector<Tip> &tips, const ExPolygons &holes, float half_line, bool allowed)
    {
        std::set<size_t> corners;
        if (allowed)
            for (const ExPolygon &hole : opening_ex(holes, half_line))
                for (const Tip &tip : tips)
                    if (! intersection_ex(ExPolygons{ hole }, Polygons{ tip.area }).empty())
                        corners.insert(tip.corner);
        for (size_t corner : corners)
            for (const Bend &bend : m_bends[corner]) {
                double &radius = bend.path->vertices[bend.vertex].radius;
                radius *= radius * (1. / std::cos(bend.half_turn()) - 1.) < 2. * min_change() ? 0. : 0.75;
            }
        return ! corners.empty();
    }

    // Closes what curves between thin parts leave open: with infill if it is large or beside other infill, and with a loop or gap fill otherwise.
    // Returns what is left to gap fill.
    ExPolygons close_holes(const std::vector<Tip> &tips, ExPolygons &for_infill, const ExPolygons &inner_area, ExPolygons &gaps, VariableWidthLines &loops, const TangoWallsParams &params) const
    {
        std::vector<BoundingBox> boxes;
        Polygons                 areas;
        for (const Tip &tip : tips) {
            boxes.push_back(tip.area.bounding_box());
            areas.push_back(tip.area);
        }
        Polygons covered = to_polygons(gaps);
        for (const Path &path : m_paths)
            for (size_t i = 1; i < path.line->size(); ++i) {
                const ExtrusionJunction &from = path.line->junctions[i - 1], &to = path.line->junctions[i];
                BoundingBox              box(Points{ from.p, to.p });
                box.offset(0.5 * double(std::max(from.w, to.w)));
                if (from.p == to.p || std::none_of(boxes.begin(), boxes.end(), [&box](const BoundingBox &other) { return box.overlap(other); }))
                    continue;
                Points around;
                for (const ExtrusionJunction *end : { &from, &to })
                    for (int j = 0; j < 16; ++j)
                        around.push_back(end->p + (Eigen::Rotation2Dd(j * PI / 8.) * Vec2d(0.5 * double(end->w), 0.)).cast<coord_t>());
                covered.push_back(Geometry::convex_hull(std::move(around)));
            }
        ExPolygons holes = opening_ex(diff_ex(areas, covered), scaled<float>(0.02));
        if (params.max_gap > 0 && params.wall_count > 1) {
            // Together with the gaps beside them.
            ExPolygons open_areas = holes, filled;
            for (const ExPolygon &gap : gaps)
                if (const BoundingBox box = gap.contour.bounding_box(); is_small(gap, params.inner) &&
                    std::any_of(boxes.begin(), boxes.end(), [&box](const BoundingBox &other) { return box.overlap(other); }))
                    open_areas.push_back(gap);
            for (const ExPolygon &hole : closing_ex(open_areas, 0.06f * float(params.inner.nominal)))
                if (intersection_ex(hole, inner_area).empty())
                    append_loops(hole, 1, params.inner, loops, filled);
            if (! filled.empty()) {
                holes = diff_ex(holes, filled);
                gaps  = diff_ex(gaps, filled);
            }
        }
        const float max_gap = float(std::max(params.max_gap, params.narrow_infill));
        ExPolygons  for_lines;
        for (const ExPolygon &hole : holes) {
            ExPolygons grown = offset_ex(hole, scaled<float>(0.01));
            if (! offset_ex(hole, -0.5f * max_gap).empty() || ! intersection_ex(grown, inner_area).empty())
                append(for_infill, std::move(grown));
            else {
                append(gaps, grown);
                append(for_lines, std::move(grown));
            }
        }
        return for_lines;
    }

    // A curve may take the place of a gap.
    static void cut_gaps(ExPolygons &gaps, const Polygons &bent)
    {
        std::vector<BoundingBox> boxes;
        for (const Polygon &curve : bent)
            boxes.push_back(curve.bounding_box());
        ExPolygons out;
        for (ExPolygon &gap : gaps) {
            const BoundingBox box = gap.contour.bounding_box();
            Polygons          across;
            for (size_t i = 0; i < bent.size(); ++i)
                if (box.overlap(boxes[i]))
                    across.push_back(bent[i]);
            if (across.empty() || intersection_ex(gap, across).empty())
                out.push_back(std::move(gap));
            else
                append(out, opening_ex(diff_ex(gap, across), scaled<float>(0.02)));
        }
        gaps = std::move(out);
    }

    // The infill also takes the smaller gaps beside what it gets, like those between the tips of sharp corners.
    static void take_gaps(ExPolygons &for_infill, ExPolygons &gaps)
    {
        std::vector<BoundingBox> boxes;
        for (const ExPolygon &area : for_infill)
            boxes.push_back(area.contour.bounding_box());
        gaps.erase(std::remove_if(gaps.begin(), gaps.end(), [&](const ExPolygon &gap) {
            const BoundingBox box = gap.contour.bounding_box().inflated(scaled<double>(0.02));
            for (size_t i = 0; i < boxes.size(); ++i)
                if (box.overlap(boxes[i]) && gap.area() < for_infill[i].area())
                    if (ExPolygons grown = offset_ex(gap, scaled<float>(0.02)); ! intersection_ex(grown, for_infill[i]).empty()) {
                        append(for_infill, std::move(grown));
                        return true;
                    }
            return false;
        }), gaps.end());
    }

    const AABBTreeLines::LinesDistancer<Line> m_outline;
    const TangoCorners                    &m_corners;
    std::vector<Path>                         m_paths;
    // By the line of the outline that ends at the corner.
    std::map<size_t, std::vector<Bend>>       m_bends;
};

} // namespace

TangoWalls generate_tango_walls(const ExPolygons &outline, const TangoWallsParams &params)
{
    std::vector<SharpCorner> corners = find_sharp_corners(outline, params);
    if (corners.empty())
        return generate_walls(outline, params);
    TangoWalls     out   = generate_walls(with_cut_corners(outline, corners), params);
    const size_t tried = corners.size();
    remove_open_corners(corners, out);
    if (corners.size() < tried)
        out = generate_walls(with_cut_corners(outline, corners), params);
    return out;
}

void straighten_steps(std::vector<VariableWidthLines> &walls)
{
    for (Ring &ring : closed_inner_walls(walls)) {
        ring.detours = find_steps(ring);
        if (ring.detours.empty())
            continue;
        // The wall starts where it did, or behind the step that is there.
        const auto   around = std::find_if(ring.detours.begin(), ring.detours.end(), [](const Ring::Detour &step) { return step.from > step.to; });
        const double start  = around == ring.detours.end() ? 0. : around->to;
        take_way(ring, start);
    }
}

void join_short_walls(std::vector<VariableWidthLines> &walls, double min_length)
{
    std::vector<Ring> rings = closed_inner_walls(walls);
    std::stable_sort(rings.begin(), rings.end(), [](const Ring &a, const Ring &b) { return a.length() < b.length(); });
    if (rings.size() < 2 || rings.front().length() >= min_length)
        return;

    const RingEdges edges(rings);
    // A wall joins longer ones only, so all that join it have done so before.
    for (size_t i = 0; i < rings.size(); ++i) {
        Ring &ring = rings[i];
        if (ring.total < min_length)
            if (const std::optional<Joint> joint = find_joint(rings, i, edges)) {
                Ring                          &host = rings[joint->host];
                // Both walls leave out a stretch as long as the links between them are wide, so what they fill stays the same.
                const double                   half = 0.5 * double(joint->width);
                std::vector<ExtrusionJunction> way  = ring.way(joint->place + half, joint->place - half);
                if (! joint->opposite)
                    std::reverse(way.begin(), way.end());
                const auto link = [&joint, &host](const Point &point) { return ExtrusionJunction(point, joint->width, coord_t(host.wall->inset_idx)); };
                const double from = joint->host_place - half, to = joint->host_place + half;
                way.insert(way.begin(), { link(host.at(from).p), link(way.front().p) });
                way.insert(way.end(), { link(way.back().p), link(host.at(to).p) });
                host.detours.push_back({ from, to, std::move(way) });
                host.total += ring.total;
                // The order of the walls goes by the depth, so that of the wall next to the outer one counts.
                host.wall->inset_idx = std::min(host.wall->inset_idx, ring.wall->inset_idx);
                ring.wall->clear();
                continue;
            }
        if (! ring.detours.empty())
            take_way(ring, 0.);
    }
    for (VariableWidthLines &lines : walls)
        lines.erase(std::remove_if(lines.begin(), lines.end(), [](const ExtrusionLine &line) { return line.empty(); }), lines.end());
}

void join_pinched_walls(std::vector<VariableWidthLines> &walls)
{
    const std::vector<Pinch> pinches = find_pinches(closed_inner_walls(walls));
    if (pinches.empty())
        return;
    const auto         closed = [](const ExtrusionLine &line) { return line.is_closed && line.inset_idx > 0; };
    VariableWidthLines inner;
    for (const VariableWidthLines &lines : walls)
        std::copy_if(lines.begin(), lines.end(), std::back_inserter(inner), closed);
    bool any = false;
    for (const Pinch &pinch : pinches)
        any |= join_at(inner, pinch);
    if (! any)
        return;
    for (VariableWidthLines &lines : walls)
        lines.erase(std::remove_if(lines.begin(), lines.end(), closed), lines.end());
    for (ExtrusionLine &line : inner)
        walls[std::min(line.inset_idx, walls.size() - 1)].emplace_back(std::move(line));
}

void shape_inner_corners(std::vector<VariableWidthLines> &walls, ExPolygons &inner_area, ExPolygons &gaps, const ExPolygons &outline, const TangoCorners &corners, const TangoWallsParams &params)
{
    if (corners.type != TangoCornerType::Sharp && ! outline.empty() && ! walls.empty())
        CornerShaper(walls, outline, corners).shape(walls, inner_area, gaps, params);
}

ExPolygons tango_infill_rooms(const ExPolygons &inner_area, const TangoWallsParams &params)
{
    ExPolygons rooms = opening_ex(inner_area, 0.5f * float(std::max(params.max_gap, params.narrow_infill)));
    rooms.erase(std::remove_if(rooms.begin(), rooms.end(), [&params](const ExPolygon &room) {
        return area(offset_ex(room, float(params.infill_overlap))) < params.min_infill_area; }), rooms.end());
    return rooms;
}

ExPolygons tango_small_rooms(const ExPolygons &inner_area, const TangoWallsParams &params)
{
    const ExPolygons large = tango_infill_rooms(inner_area, params);
    // Something narrower than this is a gap.
    const double gap = params.max_gap > 0 ? params.max_gap : 0.5 * params.narrow_infill;
    if (area(inner_area) - area(large) < Slic3r::sqr(gap))
        return {};
    ExPolygons rooms = large.empty() ? inner_area : opening_ex(diff_ex(inner_area, large, ApplySafetyOffset::Yes), 0.05f * float(params.inner.nominal));
    rooms.erase(std::remove_if(rooms.begin(), rooms.end(), [gap](const ExPolygon &room) { return offset_ex(room, -0.5f * float(gap)).empty(); }), rooms.end());
    return rooms;
}

// The axis leaves the middle of a blunt end for one of its corners, while a line goes straight on into a tip.
static void cut_hook(ThickPolyline &line)
{
    size_t corner = 0;
    double length = 0.;
    for (size_t i = 1; i + 1 < line.points.size(); ++i) {
        length += (line.points[i] - line.points[i - 1]).cast<double>().norm();
        if (line.width[2 * i - 1] - line.width.front() > 0.5 * length)
            corner = i;
    }
    if (corner == 0)
        return;
    ThickPolyline rest = line;
    rest.points.erase(rest.points.begin(), rest.points.begin() + corner);
    rest.width.erase(rest.width.begin(), rest.width.begin() + 2 * corner);
    if (rest.length() > 2. * rest.width.front() && (rest.first_point() - line.first_point()).cast<double>().normalized().dot(direction(rest)) < 0.95)
        line = std::move(rest);
}

// Replaces stretches shorter than a line width that are almost straight by one piece as wide as they are on average.
static void even_out(ThickPolyline &line, double nominal)
{
    ThickPolyline out;
    out.points.push_back(line.first_point());
    for (size_t i = 0; i + 1 < line.points.size();) {
        size_t last   = i + 1;
        double length = 0., area = 0., width = 0.;
        for (size_t j = i + 1; j < line.points.size(); ++j) {
            const double piece = (line.points[j] - line.points[j - 1]).cast<double>().norm();
            length += piece;
            area += 0.5 * (line.width[2 * j - 2] + line.width[2 * j - 1]) * piece;
            if (length > nominal)
                break;
            const Line straight(line.points[i], line.points[j]);
            if (j > i + 1 && straight.length() > 0.5 * length && std::all_of(line.points.begin() + i + 1, line.points.begin() + j, [&](const Point &point) {
                    return straight.distance_to(point) < 0.1 * nominal; })) {
                last  = j;
                width = area / straight.length();
            }
        }
        out.points.push_back(line.points[last]);
        if (last == i + 1)
            out.width.insert(out.width.end(), { line.width[2 * i], line.width[2 * i + 1] });
        else
            out.width.insert(out.width.end(), 2, width);
        i = last;
    }
    line.points = std::move(out.points);
    line.width  = std::move(out.width);
}

ThickPolylines tango_gap_lines(const ExPolygon &gap, const TangoWallsParams::Width &limits, bool even)
{
    TangoWallsParams params;
    params.outer         = limits;
    params.min_feature   = limits.min;
    ThickPolylines lines = middle_lines(gap, {}, params);
    const AABBTreeLines::LinesDistancer<Line> edge(to_lines(gap));
    for (ThickPolyline &line : lines) {
        for (coordf_t &width : line.width)
            width = std::min(width, coordf_t(limits.max));
        for (int end = 0; end < 2; ++end) {
            if (line.endpoints.first) {
                cut_hook(line);
                const Point first = line.first_point();
                const Vec2d ahead = (first - line.points[1]).cast<double>().normalized() * double(limits.max);
                if (const auto crossed = edge.intersections_with_line<true>(Line(first, first + ahead.cast<coord_t>())); ! crossed.empty()) {
                    line.points.insert(line.points.begin(), crossed.front().first);
                    line.width.insert(line.width.begin(), 2, line.width.front());
                }
            }
            line.reverse();
        }
    }
    lines.erase(std::remove_if(lines.begin(), lines.end(), [](const ThickPolyline &line) {
        return line.endpoints.first && line.endpoints.second && line.length() < 2. * *std::max_element(line.width.begin(), line.width.end()); }), lines.end());
    if (even)
        for (ThickPolyline &line : lines)
            even_out(line, limits.nominal);
    return lines;
}

} // namespace Slic3r
