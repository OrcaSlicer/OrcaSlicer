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

// Two sides face each other, and share the space between them, up to this angle (20 degrees). A wider wedge is a corner:
// the walls turn in it and leave no gap.
constexpr double facing_cos = 0.93969;
// Consecutive edges count as one curve up to this angle (30 degrees).
constexpr double curve_cos  = 0.86603;
// Keeps corners sharp down to that angle where walls too close to each other are removed.
constexpr double corner_miter_limit = 6.;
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
            past = (n * r - to_end).dot(facing) < facing_cos * r;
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

double step_length(const Samples &samples, size_t i)
{
    return (samples[(i + 1) % samples.size()].point - samples[i].point).cast<double>().norm();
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

// Gives the samples of a corner the widths between those of its sides, or the wider one if a side has room for it.
void bridge_corners(Samples &samples, double room_from)
{
    const size_t n = samples.size();
    size_t first = 0;
    while (first < n && samples[first].thickness == unknown)
        ++first;
    for (size_t k = 0; k < n;) {
        const size_t from = (first + k) % n;
        size_t       gap  = 1;
        double       length = step_length(samples, from);
        while (samples[(from + gap) % n].thickness == unknown) {
            length += step_length(samples, (from + gap) % n);
            ++gap;
        }
        const size_t to = (from + gap) % n;
        double       at = 0.;
        const bool   room = samples[from].thickness >= room_from || samples[to].thickness >= room_from;
        for (size_t j = 1; j < gap; ++j) {
            at += step_length(samples, (from + j - 1) % n);
            if (room) {
                samples[(from + j) % n].width = std::max(samples[from].width, samples[to].width);
                continue;
            }
            samples[(from + j) % n].width = samples[from].width + (samples[to].width - samples[from].width) * (length > 0. ? at / length : 0.);
        }
        k += gap;
    }
}

// Keeps the walls of a thin part wide until past its end, as smoothing within it would open a gap between them.
void widen_into_room(Samples &samples, double reach, double room_from)
{
    const size_t        n = samples.size();
    std::vector<double> widest(n);
    for (size_t i = 0; i < n; ++i) {
        widest[i] = samples[i].width;
        if (samples[i].thickness < room_from)
            continue;
        double distance = 0.;
        for (size_t j = i, k = 1; k < n; ++k) {
            distance += step_length(samples, j);
            if (distance > reach)
                break;
            j = (j + 1) % n;
            widest[i] = std::max(widest[i], samples[j].width);
        }
        distance = 0.;
        for (size_t j = i, k = 1; k < n; ++k) {
            j = (j + n - 1) % n;
            distance += step_length(samples, j);
            if (distance > reach)
                break;
            widest[i] = std::max(widest[i], samples[j].width);
        }
    }
    for (size_t i = 0; i < n; ++i)
        samples[i].width = widest[i];
}

// Spreads the steps between wall counts over a length, so that the walls bend instead of jumping.
void smooth_widths(Samples &samples, double reach)
{
    const size_t        n = samples.size();
    std::vector<double> smooth(n);
    for (size_t i = 0; i < n; ++i) {
        double sum = samples[i].width * reach, weight = reach;
        double distance = 0.;
        for (size_t j = i, k = 1; k < n; ++k) {
            distance += step_length(samples, j);
            if (distance >= reach)
                break;
            j = (j + 1) % n;
            sum    += samples[j].width * (reach - distance);
            weight += reach - distance;
        }
        distance = 0.;
        for (size_t j = i, k = 1; k < n; ++k) {
            j = (j + n - 1) % n;
            distance += step_length(samples, j);
            if (distance >= reach)
                break;
            sum    += samples[j].width * (reach - distance);
            weight += reach - distance;
        }
        smooth[i] = sum / weight;
    }
    for (size_t i = 0; i < n; ++i)
        samples[i].width = smooth[i];
}

// The wall widths along the contours of an area.
class WidthField
{
public:
    // Contours of the area cut into steps, and the wall width at each of their points.
    ExPolygon                        area;
    std::vector<std::vector<float>>  widths;

    // Returns nothing if all walls are nominal.
    static std::optional<WidthField> fit(const ExPolygon &area, const Sharing &sharing)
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
            }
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
            merge_short_stretches(samples, sharing, 8. * nominal);
            for (size_t j = 0; j < samples.size(); ++j)
                out.m_lines.emplace_back(samples[j].point, samples[(j + 1) % samples.size()].point);
        }
        out.m_distancer = AABBTreeLines::LinesDistancer<Line>(out.m_lines);
        agree_across(all, sharing, out.m_distancer);

        out.area.holes.resize(area.holes.size());
        for (size_t i = 0; i < all.size(); ++i) {
            Samples &samples = all[i];
            if (std::all_of(samples.begin(), samples.end(), [](const Sample &s) { return s.thickness == unknown; })) {
                for (Sample &sample : samples)
                    sample.width = nominal;
            } else {
                for (Sample &sample : samples)
                    if (sample.thickness != unknown)
                        sample.width = sharing.wall_width(sample.thickness, sample.level);
                bridge_corners(samples, sharing.room_from());
                widen_into_room(samples, nominal, sharing.room_from());
                smooth_widths(samples, nominal);
            }
            Points             &points = (i == 0 ? out.area.contour : out.area.holes[i - 1]).points;
            std::vector<float> &widths = out.widths.emplace_back();
            for (const Sample &sample : samples) {
                points.push_back(sample.point);
                widths.push_back(float(sample.width));
            }
            for (size_t j = 0; j < widths.size(); ++j)
                out.m_line_widths.emplace_back(widths[j], widths[(j + 1) % widths.size()]);
        }
        return out;
    }

    // The width of the wall whose centerline passes through the point.
    double at(const Point &point) const
    {
        const auto [distance, idx, nearest] = m_distancer.distance_from_lines_extra<false>(point);
        const Line  &line   = m_lines[idx];
        const double length = line.length();
        const double t      = length > 0. ? std::clamp((nearest - line.a.cast<double>()).norm() / length, 0., 1.) : 0.;
        return m_line_widths[idx].first + t * (m_line_widths[idx].second - m_line_widths[idx].first);
    }

private:
    Lines                                m_lines;
    std::vector<std::pair<float, float>> m_line_widths;
    AABBTreeLines::LinesDistancer<Line>  m_distancer;
};

std::vector<std::vector<float>> scaled_widths(const std::vector<std::vector<float>> &widths, float factor)
{
    std::vector<std::vector<float>> out = widths;
    for (std::vector<float> &contour : out)
        for (float &width : contour)
            width *= factor;
    return out;
}

// Removes the parts of the centerlines where the walls of both sides do not fit next to each other.
ExPolygons without_narrow_loops(const ExPolygons &centerlines, float half_min)
{
    // A sharp corner cut short would grow past its end.
    return intersection_ex(opening_ex(centerlines, half_min, jtMiter, corner_miter_limit), centerlines);
}

template<class WidthAt> ExtrusionLine closed_wall(const Polygon &centerline, size_t depth, const WidthAt &width_at)
{
    ExtrusionLine line(depth, false);
    line.is_closed = true;
    line.junctions.reserve(centerline.points.size() + 1);
    // Like Arachne's, contours run clockwise and holes counterclockwise.
    for (auto point = centerline.points.rbegin(); point != centerline.points.rend(); ++point)
        line.junctions.emplace_back(*point, width_at(*point), coord_t(depth));
    line.junctions.push_back(line.junctions.front());
    return line;
}

template<class WidthAt> void append_walls(const ExPolygons &centerlines, size_t depth, const WidthAt &width_at, VariableWidthLines &out)
{
    for (const ExPolygon &centerline : centerlines) {
        out.emplace_back(closed_wall(centerline.contour, depth, width_at));
        for (const Polygon &hole : centerline.holes)
            out.emplace_back(closed_wall(hole, depth, width_at));
    }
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

// Lines through the middle of the parts too thin for a wall on each side.
void append_thin_walls(const ExPolygons &gaps, const AkdWallsParams &params, VariableWidthLines &out)
{
    ThickPolylines middles;
    for (const ExPolygon &gap : opening_ex(gaps, 0.5f * float(params.min_feature))) {
        const size_t found = middles.size();
        gap.medial_axis(params.min_feature, 2.5 * params.outer.min, &middles);
        // The medial axis drops short lines, but a neck or the tip of a spike still needs one.
        if (middles.size() == found && ! offset_ex(gap, -0.5f * float(params.outer.min)).empty())
            middles.emplace_back(straight_line(gap));
    }
    for (const ThickPolyline &middle : middles) {
        ExtrusionLine &line = out.emplace_back(0, true);
        for (size_t i = 0; i < middle.points.size(); ++i)
            line.junctions.emplace_back(middle.points[i], std::clamp(coord_t(middle.width[i == 0 ? 0 : 2 * i - 1]), params.outer.min, params.outer.max), 0);
    }
}

} // namespace

AkdWalls generate_akd_walls(const ExPolygons &outline, const AkdWallsParams &params)
{
    AkdWalls out;
    out.inner_area = outline;
    for (size_t depth = 0; depth < params.wall_count && ! out.inner_area.empty(); ++depth) {
        const bool   outer = depth == 0;
        const int    left  = int(params.wall_count - depth);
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
            const double all_nominal = 2. * (width.nominal + params.outer_wall_clearance + inner_loops * params.inner.nominal);
            sharing.widen_from = 2. * (width.nominal + params.outer_wall_clearance + inner_loops * inner_max);
            sharing.widen_to   = std::min(all_nominal + params.max_gap, sharing.widen_from + 2. * (width.max - width.nominal));
            if (sharing.widen_to <= sharing.widen_from)
                sharing.widen_to = 0.;
        } else
            sharing.open_from = sharing.nominal_from = 2. * left * width.nominal + std::min(double(std::max(params.narrow_infill, params.max_gap)), 2. * left * (width.max - width.nominal));

        const float        half_nominal = 0.5f * float(width.nominal);
        // Two walls closer than this do not fit side by side.
        const float        half_min     = 0.5f * float(width.min) - float(SCALED_EPSILON);
        const ExPolygons   areas        = std::move(out.inner_area);
        VariableWidthLines lines;
        ExPolygons         covered, inside;
        for (const ExPolygon &area : areas) {
            if (const std::optional<WidthField> field = WidthField::fit(area, sharing); ! field) {
                ExPolygons centerlines = without_narrow_loops(offset_ex(area, -half_nominal), half_min);
                append(covered, offset_ex(centerlines, half_nominal + ClipperSafetyOffset, jtMiter, corner_miter_limit));
                append(inside, offset_ex(centerlines, -half_nominal));
                append_walls(centerlines, depth, [&width](const Point &) { return width.nominal; }, lines);
            } else {
                ExPolygons centerlines = without_narrow_loops(variable_offset_inner_ex(field->area, scaled_widths(field->widths, -0.5f), DefaultMiterLimit), half_min);
                for (const ExPolygon &centerline : centerlines) {
                    std::vector<std::vector<float>> half_widths;
                    for (size_t i = 0; i <= centerline.holes.size(); ++i) {
                        std::vector<float> &half_width = half_widths.emplace_back();
                        for (const Point &point : (i == 0 ? centerline.contour : centerline.holes[i - 1]).points)
                            half_width.push_back(0.5f * float(field->at(point)));
                    }
                    append(covered, offset_ex(variable_offset_outer_ex(centerline, half_widths, corner_miter_limit), ClipperSafetyOffset));
                    append(inside, variable_offset_inner_ex(centerline, scaled_widths(half_widths, -1.f), DefaultMiterLimit));
                }
                VariableWidthLines walls;
                append_walls(centerlines, depth, [&field](const Point &point) {
                    return std::max(coord_t(std::lround(field->at(point) / double(width_step))), coord_t(1)) * width_step;
                }, walls);
                const int64_t deviation = int64_t(params.tolerance) * int64_t(params.tolerance);
                const int64_t segment   = int64_t(width.nominal) * int64_t(width.nominal);
                for (ExtrusionLine &wall : walls)
                    wall.simplify(segment, deviation, Arachne::meshfix_maximum_extrusion_area_deviation());
                append(lines, std::move(walls));
            }
        }
        ExPolygons gaps = diff_ex(areas, covered);
        if (outer)
            append_thin_walls(gaps, params, lines);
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

} // namespace Slic3r
