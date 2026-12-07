#include "../ClipperUtils.hpp"
#include "../ExPolygon.hpp"
#include "../Surface.hpp"
#include "../VariableWidth.hpp"
#include "Algorithm/LineSplit.hpp"
#include "Arachne/WallToolPaths.hpp"

#include "FillConcentric.hpp"
#include "libslic3r/Fill/FillBase.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Arachne/utils/ExtrusionLine.hpp"
#include "FillCornerSmoothing.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Polygon.hpp"
#include <algorithm>
#include "libslic3r/PrintConfig.hpp"
#include <cstddef>
#include <cassert>
#include <limits>
#include <libslic3r/ShortestPath.hpp>
#include <utility>
#include <vector>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <tuple>
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/AABBTreeLines.hpp"
#include "libslic3r/Line.hpp"
#include "ankerl/unordered_dense.h"
#include <tbb/blocked_range.h>
#include <tbb/parallel_for.h>

namespace Slic3r {

namespace {

struct ConcentricPath
{
    ThickPolyline polyline;
    size_t        depth;
    bool          closed;
};

// phi = d_contour / (d_contour + d_hole) and tau = 1 / |grad phi| at a point inside a ring.
class RingField
{
public:
    RingField(const Polygon &contour, const Polygon &hole) : m_contour(contour.lines()), m_hole(hole.lines()) {}

    std::pair<double, double> at(const Point &point) const
    {
        const auto   c      = m_contour.distance_from_lines_extra<false>(point);
        const auto   h      = m_hole.distance_from_lines_extra<false>(point);
        const double dc     = std::get<0>(c);
        const double dh     = std::get<0>(h);
        const double across = dc + dh;
        if (dc < 1. || dh < 1.)
            return {dc / across, across};
        const Vec2d  p        = point.cast<double>();
        const double gradient = ((p - std::get<2>(c)) * (dh / dc) - (p - std::get<2>(h)) * (dc / dh)).norm();
        return {dc / across, across * across / std::max(gradient, 1e-6 * across)};
    }

private:
    AABBTreeLines::LinesDistancer<Line> m_contour;
    AABBTreeLines::LinesDistancer<Line> m_hole;
};

// phi on a grid over a ring, exact at the nodes inside it and -1 beyond its contour or 2 inside its hole elsewhere.
class RingGrid
{
public:
    RingGrid(const RingField &field, const Polygon &contour, const Polygon &hole, coord_t step)
        : m_bbox(contour.bounding_box()), m_step(step)
    {
        m_bbox.offset(2 * step);
        m_cols = int((m_bbox.max.x() - m_bbox.min.x()) / step) + 2;
        m_rows.resize(size_t((m_bbox.max.y() - m_bbox.min.y()) / step) + 2);
        const Lines contour_lines = contour.lines();
        const Lines hole_lines    = hole.lines();
        tbb::parallel_for(tbb::blocked_range<size_t>(0, m_rows.size()), [&](const tbb::blocked_range<size_t> &range) {
            std::vector<coord_t> xs;
            for (size_t j = range.begin(); j < range.end(); ++j) {
                Row          &row   = m_rows[j];
                const coord_t y     = node(0, int(j)).y();
                auto          cross = [y](const Lines &lines, std::vector<coord_t> &out) {
                    for (const Line &l : lines)
                        if ((l.a.y() <= y) != (l.b.y() <= y))
                            out.push_back(l.a.x() + coord_t(double(y - l.a.y()) * double(l.b.x() - l.a.x()) / double(l.b.y() - l.a.y())));
                };
                xs.clear();
                cross(contour_lines, xs);
                cross(hole_lines, row.hole_x);
                xs.insert(xs.end(), row.hole_x.begin(), row.hole_x.end());
                std::sort(xs.begin(), xs.end());
                std::sort(row.hole_x.begin(), row.hole_x.end());
                for (size_t k = 0; k + 1 < xs.size(); k += 2) {
                    const int begin = int((xs[k] - m_bbox.min.x()) / step) + 1;
                    const int end   = int((xs[k + 1] - m_bbox.min.x() + step - 1) / step);
                    if (begin >= end)
                        continue;
                    row.runs.push_back({begin, end, row.phi.size()});
                    for (int i = begin; i < end; ++i) {
                        const auto [phi, tau] = field.at(node(i, int(j)));
                        row.phi.push_back(float(phi));
                        row.tau.push_back(float(tau));
                    }
                }
            }
        });
    }

    // tau at the nodes with phi_min < phi < phi_max.
    std::vector<float> taus(double phi_min, double phi_max) const
    {
        std::vector<float> out;
        for (const Row &row : m_rows)
            for (size_t n = 0; n < row.phi.size(); ++n)
                if (row.phi[n] > phi_min && row.phi[n] < phi_max)
                    out.push_back(row.tau[n]);
        return out;
    }

    // The levels of phi, ascending, in one marching squares pass, each one counterclockwise loop, or none at all.
    Polygons levels(const std::vector<double> &values) const
    {
        struct Segment { uint64_t from, to; Vec2d point; };
        std::vector<std::vector<Segment>> segments(values.size());
        std::vector<std::pair<int, int>>  spans;
        const int                         ci[4] = {0, 1, 1, 0}, cj[4] = {0, 0, 1, 1};
        for (int j = 0; j + 1 < int(m_rows.size()); ++j) {
            spans.clear();
            for (const int r : {j, j + 1})
                for (const Run &run : m_rows[r].runs)
                    spans.emplace_back(std::max(0, run.begin - 1), std::min(m_cols - 1, run.end));
            std::sort(spans.begin(), spans.end());
            int done = 0;
            for (const auto &[span_begin, span_end] : spans) {
                for (int i = std::max(span_begin, done); i < span_end; ++i) {
                    double v[4];
                    bool   exact[4];
                    for (int c = 0; c < 4; ++c)
                        v[c] = value(i + ci[c], j + cj[c], exact[c]);
                    const uint64_t keys[4] = {(uint64_t(j) * m_cols + i) * 2, (uint64_t(j) * m_cols + i + 1) * 2 + 1,
                                              (uint64_t(j + 1) * m_cols + i) * 2, (uint64_t(j) * m_cols + i) * 2 + 1};
                    const size_t k_first = std::lower_bound(values.begin(), values.end(), *std::min_element(v, v + 4)) - values.begin();
                    const size_t k_last  = std::lower_bound(values.begin(), values.end(), *std::max_element(v, v + 4)) - values.begin();
                    for (size_t k = k_first; k < k_last; ++k) {
                        const double t = values[k];
                        int          starts[2], ends[2], n_starts = 0, n_ends = 0;
                        for (int e = 0; e < 4; ++e) {
                            if (v[e] > t && v[(e + 1) % 4] <= t)
                                starts[n_starts++] = e;
                            else if (v[e] <= t && v[(e + 1) % 4] > t)
                                ends[n_ends++] = e;
                        }
                        for (int s = 0; s < n_starts; ++s) {
                            const int a = starts[s], b = (a + 1) % 4;
                            // Next to a node outside the ring the crossing is not where phi says.
                            if (!exact[a] || !exact[b])
                                return {};
                            // A saddle pairs the crossings around the corners the centre does not share.
                            const int    end = n_starts == 1 ? ends[0] : ((v[0] + v[1] + v[2] + v[3]) * 0.25 > t ? b : (a + 3) % 4);
                            const Vec2d  pa  = node(i + ci[a], j + cj[a]).cast<double>();
                            const Vec2d  pb  = node(i + ci[b], j + cj[b]).cast<double>();
                            segments[k].push_back({keys[a], keys[end], pa + (t - v[a]) / (v[b] - v[a]) * (pb - pa)});
                        }
                    }
                }
                done = std::max(done, span_end);
            }
        }

        Polygons out;
        for (const std::vector<Segment> &segs : segments) {
            if (segs.size() < 3)
                return {};
            ankerl::unordered_dense::map<uint64_t, size_t> by_start;
            by_start.reserve(segs.size());
            for (size_t s = 0; s < segs.size(); ++s)
                if (!by_start.emplace(segs[s].from, s).second)
                    return {};
            Polygon           loop;
            std::vector<char> used(segs.size(), 0);
            size_t            cur = 0;
            do {
                used[cur] = 1;
                loop.points.emplace_back(coord_t(std::lround(segs[cur].point.x())), coord_t(std::lround(segs[cur].point.y())));
                const auto next = by_start.find(segs[cur].to);
                if (next == by_start.end())
                    return {};
                cur = next->second;
            } while (!used[cur]);
            if (cur != 0 || loop.points.size() != segs.size())
                return {};
            out.push_back(std::move(loop));
        }
        return out;
    }

private:
    struct Run { int begin, end; size_t offset; };
    struct Row
    {
        std::vector<Run>     runs;
        std::vector<float>   phi;
        std::vector<float>   tau;
        std::vector<coord_t> hole_x;
    };

    Point node(int i, int j) const { return {m_bbox.min.x() + coord_t(i) * m_step, m_bbox.min.y() + coord_t(j) * m_step}; }

    double value(int i, int j, bool &exact) const
    {
        const Row &row = m_rows[j];
        for (const Run &run : row.runs)
            if (i >= run.begin && i < run.end) {
                exact = true;
                return row.phi[run.offset + size_t(i - run.begin)];
            }
        exact               = false;
        const size_t  holes = std::lower_bound(row.hole_x.begin(), row.hole_x.end(), node(i, j).x()) - row.hole_x.begin();
        return holes % 2 ? 2. : -1.;
    }

    BoundingBox      m_bbox;
    coord_t          m_step;
    int              m_cols;
    std::vector<Row> m_rows;
};

// Puts back the sharp corners marching squares cuts short where phi has a crease.
void restore_corners(Polygon &loop, double max_cut)
{
    Points      &pts = loop.points;
    const size_t n   = pts.size();
    auto         len = [&](size_t i) { return (pts[(i + 1) % n] - pts[i]).cast<double>().norm(); };
    std::vector<char> drop(n, 0);
    std::vector<std::pair<size_t, Point>> corners;
    for (size_t side = 0; side < n; ++side) {
        if (len(side) < max_cut || len((side + 1) % n) >= max_cut)
            continue;
        size_t next = (side + 1) % n;
        double cut  = 0.;
        while (next != side && len(next) < max_cut)
            cut += len(next), next = (next + 1) % n;
        if (next == side || cut > 1.5 * max_cut)
            continue;
        const Vec2d a  = pts[side].cast<double>(), b = pts[(side + 1) % n].cast<double>();
        const Vec2d c  = pts[next].cast<double>(), d = pts[(next + 1) % n].cast<double>();
        const Vec2d ab = b - a, cd = d - c;
        const double cross = ab.x() * cd.y() - ab.y() * cd.x();
        if (std::atan2(std::abs(cross), ab.dot(cd)) < PI / 6.)
            continue;
        const Vec2d corner = a + ab * (((c - a).x() * cd.y() - (c - a).y() * cd.x()) / cross);
        if ((corner - 0.5 * (b + c)).norm() > max_cut)
            continue;
        for (size_t i = (side + 1) % n; i != next; i = (i + 1) % n)
            drop[i] = 1;
        drop[next] = 1;
        corners.emplace_back((side + 1) % n, Point(coord_t(std::lround(corner.x())), coord_t(std::lround(corner.y()))));
    }
    if (corners.empty())
        return;
    for (const auto &[at, corner] : corners)
        pts[at] = corner, drop[at] = 0;
    Points kept;
    for (size_t i = 0; i < n; ++i)
        if (!drop[i])
            kept.push_back(pts[i]);
    pts = std::move(kept);
}

// Bounds of the loop spacing relative to the set one: line widths on a solid surface, local density on a sparse one.
struct SpacingBounds { double min, max; };
constexpr SpacingBounds solid_bounds{0.85, 1.5};
constexpr SpacingBounds sparse_bounds{0.7, 1.6};

// The loop count nearest median(tau) / spacing that keeps tau / count in bounds between levels (k + offset) / count, or 0.
int ring_loop_count(const RingGrid &grid, double spacing, double offset, const SpacingBounds &bounds)
{
    std::vector<float> taus = grid.taus(0., 1.);
    if (taus.empty())
        return 0;
    std::nth_element(taus.begin(), taus.begin() + taus.size() / 2, taus.end());
    const int                loops = std::max(1, int(std::lround(taus[taus.size() / 2] / spacing)));
    const std::vector<float> band  = grid.taus(offset / loops, 1. - offset / loops);
    if (band.empty())
        return 0;
    const auto [tau_min, tau_max] = std::minmax_element(band.begin(), band.end());
    const int fewest              = std::max(1, int(std::ceil(*tau_max / (bounds.max * spacing))));
    const int most                = int(std::floor(*tau_min / (bounds.min * spacing)));
    return fewest > most ? 0 : std::clamp(loops, fewest, most);
}

} // namespace

ThickPolylines blended_ring_loops(const ExPolygon &expolygon, coord_t spacing, double resolution)
{
    // The outermost loops are centred on the surface's edges, as Arachne's walls are.
    const ExPolygons outline = offset_ex(expolygon, 0.5f * float(spacing));
    if (outline.size() != 1 || outline.front().holes.size() != 1)
        return {};
    const Polygon  &contour = outline.front().contour;
    const Polygon  &hole    = outline.front().holes.front();
    const RingField field(contour, hole);
    const RingGrid  grid(field, contour, hole, std::max<coord_t>(spacing / 5, 1));

    const int loops = ring_loop_count(grid, double(spacing), 0.5, solid_bounds);
    if (loops < 1)
        return {};
    std::vector<double> values;
    for (int k = 0; k < loops; ++k)
        values.push_back((k + 0.5) / loops);
    Polygons levels = grid.levels(values);
    if (levels.empty())
        return {};

    ThickPolylines out;
    const double tolerance       = std::max(scaled<double>(resolution), double(SCALED_EPSILON));
    const double width_tolerance = 0.025 * spacing;
    double       width_min = std::numeric_limits<double>::max(), width_max = 0.;
    auto         width_at  = [&](const Point &p) {
        const double width = field.at(p).second / loops;
        width_min          = std::min(width_min, width);
        width_max          = std::max(width_max, width);
        return width;
    };
    for (int k = 0; k < loops; ++k) {
        Polygon &loop = levels[k];
        loop.douglas_peucker(tolerance);
        restore_corners(loop, 2. * spacing / 5);
        if (loop.points.size() < 3)
            return {};

        // Extra points where the width is not linear between two corners, as where a side meets a widening corner.
        ThickPolyline polyline;
        std::function<void(Point, double, Point, double, int)> add_segment =
            [&](const Point a, double wa, const Point b, double wb, int depth) {
                if (depth < 8 && (b - a).cast<double>().norm() > 4. * spacing / 5) {
                    const Point  mid((a.x() + b.x()) / 2, (a.y() + b.y()) / 2);
                    const double wm = width_at(mid);
                    if (std::abs(wm - 0.5 * (wa + wb)) > width_tolerance) {
                        add_segment(a, wa, mid, wm, depth + 1);
                        add_segment(mid, wm, b, wb, depth + 1);
                        return;
                    }
                }
                polyline.points.push_back(b);
                polyline.width.push_back(wa);
                polyline.width.push_back(wb);
            };
        const double first_width = width_at(loop.points.front());
        double       prev_width  = first_width;
        polyline.points.push_back(loop.points.front());
        for (size_t n = 1; n <= loop.points.size(); ++n) {
            const Point &b  = loop.points[n % loop.points.size()];
            const double wb = n == loop.points.size() ? first_width : width_at(b);
            add_segment(polyline.points.back(), prev_width, b, wb, 0);
            prev_width = wb;
        }
        out.push_back(std::move(polyline));
    }
    if (width_min < solid_bounds.min * spacing || width_max > solid_bounds.max * spacing)
        return {};
    return out;
}

Polygons blended_ring_offsets(const ExPolygon &region, coord_t distance, double resolution)
{
    if (region.holes.size() != 1)
        return {};
    const coord_t   step = std::max<coord_t>(distance / 10, 1);
    const RingField field(region.contour, region.holes.front());
    const RingGrid  grid(field, region.contour, region.holes.front(), step);
    const int       gaps = ring_loop_count(grid, double(distance), 0., sparse_bounds);
    if (gaps < 2)
        return {};
    std::vector<double> values;
    for (int k = 1; k < gaps; ++k)
        values.push_back(double(k) / gaps);
    Polygons levels = grid.levels(values);
    if (levels.empty())
        return {};

    Polygons     out{region.contour};
    const double tolerance = std::max(scaled<double>(resolution), double(SCALED_EPSILON));
    for (Polygon &level : levels) {
        level.douglas_peucker(tolerance);
        restore_corners(level, 2. * step);
        if (level.points.size() < 3)
            return {};
        out.push_back(std::move(level));
    }
    out.push_back(region.holes.front());
    return out;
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

    // Orca: a sparse ring is spaced evenly across, not offset from both edges until the two crowd where they meet.
    Polygons loops;
    if (params.density <= 0.9999f && contracted.size() == 1)
        loops = blended_ring_offsets(contracted.front(), distance, params.resolution);
    if (loops.empty()) {
        loops = to_polygons(contracted);
        ExPolygons last { contracted };
        while (! last.empty()) {
            last = offset2_ex(last, -(distance + min_spacing/2), +min_spacing/2);
            append(loops, to_polygons(last));
        }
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
    assert(params.use_arachne);
    assert(this->print_config != nullptr && this->print_object_config != nullptr);

    // no rotation is supported for this infill pattern
    Point   bbox_size = expolygon.contour.bounding_box().size();
    coord_t min_spacing = scaled<coord_t>(this->spacing);
    if (min_spacing <= 0)
        return;

    if (params.density > 0.9999f && !params.dont_adjust) {
        std::vector<ConcentricPath> paths;
        if (expolygon.holes.size() == 1) {
            ThickPolylines loops = blended_ring_loops(expolygon, min_spacing, params.resolution);
            for (size_t k = 0; k < loops.size(); ++k)
                paths.push_back({std::move(loops[k]), std::min(k, loops.size() - 1 - k), true});
        }

        if (paths.empty()) {
            coord_t  loops_count = std::max(bbox_size.x(), bbox_size.y()) / min_spacing + 1;
            Polygons polygons    = offset(expolygon, float(min_spacing) / 2.f);

            double min_nozzle_diameter = *std::min_element(print_config->nozzle_diameter.values.begin(), print_config->nozzle_diameter.values.end());
            Arachne::WallToolPathsParams input_params;
            input_params.min_bead_width = 0.85 * min_nozzle_diameter;
            input_params.min_feature_size = 0.25 * min_nozzle_diameter;
            input_params.wall_transition_length = 1.0 * min_nozzle_diameter;
            input_params.wall_transition_angle = 10;
            input_params.wall_transition_filter_deviation = 0.25 * min_nozzle_diameter;
            input_params.wall_distribution_count = 1;

            Arachne::WallToolPaths wallToolPaths(polygons, min_spacing, min_spacing, loops_count, 0, params.layer_height, input_params);

            for (const Arachne::VariableWidthLines &loop : wallToolPaths.getToolPaths())
                for (const Arachne::ExtrusionLine &wall : loop)
                    if (!wall.empty())
                        paths.push_back({Arachne::to_thick_polyline(wall), wall.inset_idx, wall.is_closed});
        }

        // Orca: a forced fill order prints the loops in strictly monotonic depth order so
        // that surfaces broken up by holes or slots cannot hop outward and back inward.
        const bool forced_fill_order = params.fill_order != SurfaceFillOrder::Default;
        if (forced_fill_order) {
            const bool outward = params.fill_order == SurfaceFillOrder::Outward;
            std::stable_sort(paths.begin(), paths.end(), [outward](const ConcentricPath &a, const ConcentricPath &b) {
                return outward ? a.depth > b.depth : a.depth < b.depth;
            });
        }

        // Split paths using a nearest neighbor search.
        size_t firts_poly_idx = thick_polylines_out.size();
        Point  last_pos(0, 0);
        for (ConcentricPath &path : paths) {
            if (path.closed)
                path.polyline.start_at_index(last_pos.nearest_point_index(path.polyline.points));
            thick_polylines_out.emplace_back(std::move(path.polyline));
            last_pos = thick_polylines_out.back().last_point();
        }

        // clip the paths to prevent the extruder from getting exactly on the first point of the loop
        // Keep valid paths only.
        size_t j = firts_poly_idx;
        for (size_t i = firts_poly_idx; i < thick_polylines_out.size(); ++i) {
            thick_polylines_out[i].clip_end(this->loop_clipping);
            if (thick_polylines_out[i].is_valid()) {
                if (j < i)
                    thick_polylines_out[j] = std::move(thick_polylines_out[i]);
                ++j;
            }
        }
        if (j < thick_polylines_out.size())
            thick_polylines_out.erase(thick_polylines_out.begin() + int(j), thick_polylines_out.end());

        if (!forced_fill_order)
            reorder_by_shortest_traverse(thick_polylines_out);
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
