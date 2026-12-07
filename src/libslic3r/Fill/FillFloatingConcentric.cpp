// Ported from Bambu Studio 2.9.2 (src/libslic3r/Fill/FillFloatingConcentric.cpp), used for rack printers only.
#include "FillFloatingConcentric.hpp"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <utility>
#include <vector>

#include "Point.hpp"
#include "ExtrusionEntity.hpp"
#include "ExPolygon.hpp"
#include "Polyline.hpp"
#include "Polygon.hpp"
#include "Fill/FillBase.hpp"
#include "libslic3r/Arachne/WallToolPaths.hpp"
#include "libslic3r/Arachne/utils/ExtrusionLine.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/EdgeGrid.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r {

namespace {

struct FloatingThickline : public ThickLine
{
    FloatingThickline(const Point &a, const Point &b, double wa, double wb, bool a_floating, bool b_floating)
        : ThickLine(a, b, wa, wb), is_a_floating(a_floating), is_b_floating(b_floating) {}
    bool is_a_floating;
    bool is_b_floating;
};
using FloatingThicklines = std::vector<FloatingThickline>;

FloatingThicklines floating_thicklines(const FloatingThickPolyline &pl)
{
    FloatingThicklines lines;
    if (pl.points.size() >= 2) {
        lines.reserve(pl.points.size() - 1);
        for (size_t i = 0; i + 1 < pl.points.size(); ++i)
            lines.emplace_back(pl.points[i], pl.points[i + 1], pl.width[2 * i], pl.width[2 * i + 1], pl.is_floating[i], pl.is_floating[i + 1]);
    }
    return lines;
}

// Width of the line arriving at the point (Bambu Studio's ThickPolyline::get_width_at).
coordf_t width_at(const ThickPolyline &line, size_t point_idx)
{
    return point_idx < 2 ? line.width[point_idx] : line.width[2 * point_idx - 1];
}

// Rotate a closed line so that it starts at the point idx (Bambu Studio's FloatingThickPolyline::rebase_at).
FloatingThickPolyline rebase_at(const FloatingThickPolyline &src, size_t idx)
{
    const size_t n = src.points.size();
    if (n < 2 || src.points.front() != src.points.back())
        return {};
    FloatingThickPolyline ret = src;
    for (size_t j = 0; j + 1 < n; ++j)
        ret.points[j] = src.points[(idx + j) % (n - 1)];
    ret.points[n - 1] = ret.points.front();

    ret.width.assign(2 * n - 2, 0);
    auto in_width = [&src, n](size_t i) -> double {
        if (i == 0) return src.width[0];
        if (i == n - 1) return src.width.back();
        return src.width[2 * i - 1];
    };
    auto out_width = [&src, n](size_t i) -> double {
        if (i == 0) return src.width[0];
        if (i == n - 1) return src.width.back();
        return src.width[2 * i];
    };
    ret.width[0] = out_width(idx % (n - 1));
    for (size_t j = 1; j + 1 < n; ++j) {
        const size_t i = (idx + j) % (n - 1);
        ret.width[2 * j - 1] = in_width(i);
        ret.width[2 * j]     = out_width(i);
    }
    ret.width[2 * n - 3] = ret.width.front();

    ret.is_floating.resize(n);
    for (size_t j = 0; j + 1 < n; ++j)
        ret.is_floating[j] = src.is_floating[(idx + j) % (n - 1)];
    ret.is_floating[n - 1] = ret.is_floating.front();
    return ret;
}

// Split the line into paths of a nearly constant width, separating the floating stretches from the supported ones.
ExtrusionPaths floating_thick_polyline_to_extrusion_paths(const FloatingThickPolyline &floating_polyline, ExtrusionRole role, const Flow &flow, const float tolerance)
{
    ExtrusionPaths     paths;
    FloatingThicklines lines = floating_thicklines(floating_polyline);

    size_t start_index = 0;
    double max_width = 0, min_width = 0;

    // A path under construction.
    struct Builder {
        Points pts;
        void append(const Point &p) { if (pts.empty() || pts.back() != p) pts.emplace_back(p); }
    };
    auto finish_path = [&flow, &paths, role](Builder &builder, double width, bool floating) {
        Flow new_flow = flow.with_width(unscale<float>(width) + flow.height() * float(1. - 0.25 * PI));
        ExtrusionPath path(role, new_flow.mm3_per_mm(), new_flow.width(), new_flow.height());
        path.polyline = Polyline3(Polyline(std::move(builder.pts)));
        path.floating_vertical_shell = floating;
        paths.emplace_back(std::move(path));
        builder.pts.clear();
    };
    // Emit lines [from, to) as paths, the last one ending at end_point and marked by end_floating.
    auto emit_range = [&lines, &finish_path](size_t from, size_t to, const Point &end_point, bool end_floating) {
        Builder builder;
        double  length = 0, sum = 0;
        bool    is_floating = false;
        for (size_t idx = from; idx < to; ++idx) {
            const bool curr_floating = lines[idx].is_a_floating && lines[idx].is_b_floating;
            if (curr_floating != is_floating && length != 0) {
                builder.append(lines[idx].a);
                finish_path(builder, sum / length, is_floating);
                length = sum = 0;
            }
            is_floating = curr_floating;
            const double line_length = lines[idx].length();
            length += line_length;
            sum    += line_length * (lines[idx].a_width + lines[idx].b_width) * 0.5;
            builder.append(lines[idx].a);
        }
        builder.append(end_point);
        if (length > SCALED_EPSILON)
            finish_path(builder, sum / length, end_floating);
    };

    for (int i = 0; i < (int)lines.size(); ++i) {
        const FloatingThickline line = lines[i];
        if (i == 0)
            max_width = min_width = line.a_width;

        const coordf_t line_len = line.length();
        if (line_len < SCALED_EPSILON)
            continue;

        double thickness_delta = std::max(fabs(max_width - line.b_width), fabs(min_width - line.b_width));
        if (thickness_delta > tolerance) {
            // The width changes a lot: close the paths collected so far, then handle this line.
            if (start_index != size_t(i))
                emit_range(start_index, size_t(i), lines[i].a, lines[i].is_a_floating && lines[i].is_b_floating);

            start_index = i;
            max_width = line.a_width;
            min_width = line.a_width;

            thickness_delta = fabs(line.a_width - line.b_width);
            if (thickness_delta > tolerance) {
                const unsigned int    segments = (unsigned int)ceil(thickness_delta / tolerance);
                const coordf_t        seg_len  = line_len / segments;
                Points                pp;
                std::vector<coordf_t> width;
                pp.push_back(line.a);
                width.push_back(line.a_width);
                for (size_t j = 1; j < segments; ++j) {
                    pp.push_back((line.a.cast<double>() + (line.b - line.a).cast<double>().normalized() * (j * seg_len)).cast<coord_t>());
                    const coordf_t w = line.a_width + (j * seg_len) * (line.b_width - line.a_width) / line_len;
                    width.push_back(w);
                    width.push_back(w);
                }
                pp.push_back(line.b);
                width.push_back(line.b_width);

                // Replace this line by its segments.
                lines.erase(lines.begin() + i);
                for (size_t j = 0; j < segments; ++j)
                    lines.insert(lines.begin() + i + j, FloatingThickline(pp[j], pp[j + 1], width[2 * j], width[2 * j + 1], line.is_a_floating, line.is_b_floating));
                --i;
                continue;
            }
        } else {
            max_width = std::max(max_width, std::max(line.a_width, line.b_width));
            min_width = std::min(min_width, std::min(line.a_width, line.b_width));
        }
    }
    if (start_index < lines.size())
        emit_range(start_index, lines.size(), lines.back().b, lines.back().is_a_floating && lines.back().is_b_floating);

    return paths;
}

// Mark the parts of the line that run over the floating areas. Points are inserted where the line crosses
// the border of an area, twice, once per side.
FloatingThickPolyline detect_floating_line(const ThickPolyline &line, const ExPolygons &floating_areas, const double default_width, bool force_no_detect)
{
    auto unmarked = [&line]() {
        FloatingThickPolyline res;
        res.width  = line.width;
        res.points = line.points;
        res.is_floating.resize(res.points.size(), false);
        return res;
    };

    if (force_no_detect || line.points.size() < 2)
        return unmarked();
    const BoundingBox bbox_line = get_extents(static_cast<const Polyline &>(line));
    if (! get_extents(floating_areas).overlap(bbox_line))
        return unmarked();
    const ExPolygons areas = union_ex(ClipperUtils::clip_clipper_polygons_with_subject_bbox(floating_areas, bbox_line.inflated(SCALED_EPSILON)));
    if (areas.empty() || intersection_pl(Polylines{ Polyline(line.points) }, areas).empty())
        return unmarked();

    struct Entry { Point p; int src; bool floating; };
    std::vector<Entry> entries;
    entries.reserve(line.points.size() * 2);
    bool state = false;
    for (size_t i = 0; i + 1 < line.points.size(); ++i) {
        const Point &a = line.points[i];
        const Point &b = line.points[i + 1];
        const Vec2d  v = (b - a).cast<double>();
        const double l2 = v.squaredNorm();
        // Intervals of the segment inside the floating areas, as parameters along the segment.
        std::vector<std::pair<double, double>> inside;
        if (l2 > 0) {
            for (const Polyline &piece : intersection_pl(Polylines{ Polyline(a, b) }, areas)) {
                if (piece.points.size() < 2)
                    continue;
                double t0 = (piece.points.front() - a).cast<double>().dot(v) / l2;
                double t1 = (piece.points.back() - a).cast<double>().dot(v) / l2;
                if (t0 > t1)
                    std::swap(t0, t1);
                inside.emplace_back(std::clamp(t0, 0., 1.), std::clamp(t1, 0., 1.));
            }
            std::sort(inside.begin(), inside.end());
        }
        const double eps = l2 > 0 ? double(SCALED_EPSILON) / std::sqrt(l2) : 1.;
        const bool starts_inside = ! inside.empty() && inside.front().first <= eps;
        if (i == 0) {
            state = starts_inside;
            entries.push_back({ a, 0, state });
        } else if (l2 > 0 && starts_inside != state) {
            // The vertex itself lies on the border.
            state = starts_inside;
            entries.push_back({ a, int(i), state });
        }
        // Change sides at the parameter t. A crossing at an end of the segment is carried by its vertex.
        auto cross = [&](double t) {
            const bool inner = t > eps && t < 1. - eps;
            const Point x = (a.cast<double>() + v * t).cast<coord_t>();
            if (inner)
                entries.push_back({ x, -1, state });
            state = ! state;
            if (inner)
                entries.push_back({ x, -1, state });
        };
        for (const auto &[t0, t1] : inside) {
            if (! state)
                cross(t0);
            if (t1 < 1. - eps)
                cross(t1);
        }
        entries.push_back({ b, int(i + 1), state });
    }

    // Width of an inserted point: interpolated between the nearest points of the source line.
    auto interpolate_width = [&entries, &line, default_width](size_t idx) {
        int prev_idx = int(idx);
        while (prev_idx >= 0 && entries[prev_idx].src < 0)
            --prev_idx;
        size_t next_idx = idx;
        while (next_idx < entries.size() && entries[next_idx].src < 0)
            ++next_idx;
        const double width_prev = prev_idx < 0 ? default_width : width_at(line, size_t(entries[prev_idx].src));
        const double width_next = next_idx >= entries.size() ? default_width : width_at(line, size_t(entries[next_idx].src));
        if (prev_idx < 0 || next_idx >= entries.size())
            return prev_idx < 0 ? width_next : width_prev;
        const double d_total = (entries[next_idx].p - entries[prev_idx].p).cast<double>().norm();
        const double d_curr  = (entries[idx].p - entries[prev_idx].p).cast<double>().norm();
        const double t       = d_total > 0 ? d_curr / d_total : 0.;
        return (1 - t) * width_prev + t * width_next;
    };

    FloatingThickPolyline res;
    std::vector<coordf_t> width;
    width.reserve(entries.size() * 2);
    for (size_t idx = 0; idx < entries.size(); ++idx) {
        const Entry &e = entries[idx];
        res.points.emplace_back(e.p);
        res.is_floating.emplace_back(e.floating);
        if (e.src >= 0) {
            width.emplace_back(width_at(line, prev_idx_modulo(size_t(e.src), line.points)));
            width.emplace_back(width_at(line, size_t(e.src)));
        } else {
            const double w = interpolate_width(idx);
            width.emplace_back(w);
            width.emplace_back(w);
        }
    }
    res.width.assign(width.begin() + 1, width.end() - 1);
    assert(res.width.size() == 2 * res.points.size() - 2);
    return res;
}

int start_none_floating_idx(int idx, const std::vector<int> &none_floating_count)
{
    const int backtrace_idx = idx - none_floating_count[idx] + 1;
    return backtrace_idx >= 0 ? backtrace_idx : int(none_floating_count.size()) + backtrace_idx;
}

// For each point, the number of supported points in a row ending there and the length of that run.
void get_none_floating_prefix(const Points &points, const ExPolygons &floating_areas, const Polygons &sparse_polys, std::vector<double> &none_floating_length, std::vector<int> &none_floating_count)
{
    std::vector<double>(points.size(), 0).swap(none_floating_length);
    std::vector<int>(points.size(), 0).swap(none_floating_count);

    std::vector<BoundingBox> floating_bboxs;
    for (const ExPolygon &area : floating_areas)
        floating_bboxs.emplace_back(get_extents(area));
    std::vector<BoundingBox> sparse_bboxs;
    for (const Polygon &poly : sparse_polys)
        sparse_bboxs.emplace_back(get_extents(poly));

    auto point_in_floating_area = [&](const Point &p) -> bool {
        for (size_t idx = 0; idx < sparse_polys.size(); ++idx)
            if (sparse_bboxs[idx].contains(p) && sparse_polys[idx].contains(p))
                return false;
        for (size_t idx = 0; idx < floating_areas.size(); ++idx)
            if (floating_bboxs[idx].contains(p) && floating_areas[idx].contains(p))
                return true;
        return false;
    };

    for (size_t idx = 0; idx < points.size(); ++idx) {
        const Point &p = points[idx];
        if (! point_in_floating_area(p)) {
            none_floating_count[idx] = idx == 0 ? 1 : none_floating_count[idx - 1] + 1;
            none_floating_length[idx] = none_floating_count[idx] > 1 ?
                none_floating_length[idx - 1] + (points[prev_idx_modulo(idx, points)] - p).cast<double>().norm() : 0;
        }
    }

    if (! points.empty() && none_floating_count.back() > 0) {
        for (size_t idx = 0; idx < points.size(); ++idx) {
            if (none_floating_count[idx] == 0)
                break;
            const size_t prev = prev_idx_modulo(idx, points);
            none_floating_count[idx]  = none_floating_count[prev] + 1;
            none_floating_length[idx] = none_floating_length[prev] + (points[prev] - points[idx]).cast<double>().norm();
        }
    }
}

int get_best_loop_start(const Points &points, const ExPolygons &floating_areas, const Polygons &sparse_polys)
{
    const BoundingBox poly_bbox(points);
    if (! poly_bbox.overlap(get_extents(floating_areas)))
        return 0;

    std::vector<double> none_floating_length;
    std::vector<int>    none_floating_count;
    get_none_floating_prefix(points, floating_areas, ClipperUtils::clip_clipper_polygons_with_subject_bbox(sparse_polys, poly_bbox), none_floating_length, none_floating_count);
    const int best_idx = int(std::distance(none_floating_length.begin(), std::max_element(none_floating_length.begin(), none_floating_length.end())));
    return start_none_floating_idx(best_idx, none_floating_count);
}

std::vector<int> get_loop_start_candidates(const Points &points, const ExPolygons &floating_areas, const Polygons &sparse_polys)
{
    const BoundingBox poly_bbox(points);
    std::vector<int>  candidate_list;
    if (! poly_bbox.overlap(get_extents(floating_areas))) {
        candidate_list.resize(points.size());
        std::iota(candidate_list.begin(), candidate_list.end(), 0);
        return candidate_list;
    }
    std::vector<double> none_floating_length;
    std::vector<int>    none_floating_count;
    get_none_floating_prefix(points, floating_areas, ClipperUtils::clip_clipper_polygons_with_subject_bbox(sparse_polys, poly_bbox), none_floating_length, none_floating_count);
    for (size_t idx = 0; idx < none_floating_length.size(); ++idx)
        if (none_floating_length[idx] > 0)
            candidate_list.emplace_back(start_none_floating_idx(int(idx), none_floating_count));
    return candidate_list;
}

// Close short supported gaps between floating stretches and drop floating stretches that are too short.
void smooth_floating_line(FloatingThickPolyline &line, coord_t max_gap_threshold, coord_t min_floating_threshold)
{
    if (line.points.empty())
        return;
    struct LineParts { int start; int end; bool is_floating; };

    auto build_line_parts = [](const FloatingThickPolyline &line) {
        std::vector<LineParts> line_parts;
        bool current_val = line.is_floating.front();
        int  start = 0;
        for (size_t idx = 1; idx < line.is_floating.size(); ++idx)
            if (line.is_floating[idx] != current_val) {
                line_parts.push_back({ start, int(idx - 1), current_val });
                current_val = line.is_floating[idx];
                start = int(idx);
            }
        line_parts.push_back({ start, int(line.is_floating.size() - 1), current_val });
        return line_parts;
    };

    std::vector<double> distance_prefix(line.points.size(), 0);
    for (size_t idx = 1; idx < line.points.size(); ++idx)
        distance_prefix[idx] = distance_prefix[idx - 1] + (line.points[idx] - line.points[idx - 1]).cast<double>().norm();

    {
        std::vector<LineParts>           line_parts = build_line_parts(line);
        std::vector<std::pair<int, int>> gaps_to_merge;
        for (size_t i = 1; i + 1 < line_parts.size(); ++i) {
            const LineParts &curr = line_parts[i];
            if (! curr.is_floating) {
                const LineParts &prev = line_parts[i - 1];
                const LineParts &next = line_parts[i + 1];
                if (prev.is_floating && next.is_floating && distance_prefix[next.start] - distance_prefix[prev.end] < max_gap_threshold)
                    gaps_to_merge.emplace_back(curr.start, curr.end);
            }
        }
        for (const auto &gap : gaps_to_merge)
            for (int i = gap.first; i <= gap.second; ++i)
                line.is_floating[i] = true;
    }
    {
        for (const LineParts &part : build_line_parts(line))
            if (part.is_floating && distance_prefix[part.end] - distance_prefix[part.start] < min_floating_threshold)
                for (int i = part.start; i <= part.end; ++i)
                    line.is_floating[i] = false;
    }
}

// Order the extrusions of Arachne inside out as the wall generator does, the closest next.
std::vector<const Arachne::ExtrusionLine *> toplogic_sort_extruisons(const std::vector<Arachne::ExtrusionLine *> &all_extrusions)
{
    std::vector<const Arachne::ExtrusionLine *> ordered_extrusions;
    std::vector<size_t>              blocked(all_extrusions.size(), 0);
    std::vector<std::vector<size_t>> blocking(all_extrusions.size());
    std::unordered_map<const Arachne::ExtrusionLine *, size_t> map_extrusion_to_idx;
    for (size_t idx = 0; idx < all_extrusions.size(); idx++)
        map_extrusion_to_idx.emplace(all_extrusions[idx], idx);

    auto extrusions_constrains = Arachne::WallToolPaths::getRegionOrder(all_extrusions, true);
    for (auto [before, after] : extrusions_constrains) {
        auto after_it = map_extrusion_to_idx.find(after);
        ++blocked[after_it->second];
        blocking[map_extrusion_to_idx.find(before)->second].emplace_back(after_it->second);
    }

    std::vector<bool> processed(all_extrusions.size(), false);
    Point             current_position = all_extrusions.empty() ? Point::Zero() : all_extrusions.front()->junctions.front().p;
    while (ordered_extrusions.size() < all_extrusions.size()) {
        size_t best_candidate    = 0;
        double best_distance_sqr = std::numeric_limits<double>::max();
        bool   is_best_closed    = false;

        std::vector<size_t> available_candidates;
        for (size_t candidate = 0; candidate < all_extrusions.size(); ++candidate)
            if (! processed[candidate] && ! blocked[candidate])
                available_candidates.push_back(candidate);

        std::sort(available_candidates.begin(), available_candidates.end(), [&all_extrusions](const size_t a_idx, const size_t b_idx) -> bool {
            return all_extrusions[a_idx]->is_closed < all_extrusions[b_idx]->is_closed;
        });

        for (const size_t candidate_path_idx : available_candidates) {
            auto &path = all_extrusions[candidate_path_idx];
            if (path->junctions.empty()) {
                if (best_distance_sqr == std::numeric_limits<double>::max()) {
                    best_candidate = candidate_path_idx;
                    is_best_closed = path->is_closed;
                }
                continue;
            }
            const Point  candidate_position = path->junctions.front().p;
            const double distance_sqr       = (current_position - candidate_position).cast<double>().norm();
            if (distance_sqr < best_distance_sqr) {
                if (path->is_closed || (! path->is_closed && best_distance_sqr != std::numeric_limits<double>::max()) || (! path->is_closed && ! is_best_closed)) {
                    best_candidate    = candidate_path_idx;
                    best_distance_sqr = distance_sqr;
                    is_best_closed    = path->is_closed;
                }
            }
        }

        auto &best_path = all_extrusions[best_candidate];
        ordered_extrusions.push_back(best_path);
        processed[best_candidate] = true;
        for (size_t unlocked_idx : blocking[best_candidate])
            blocked[unlocked_idx]--;

        if (! best_path->junctions.empty())
            current_position = best_path->is_closed ? best_path->junctions[0].p : best_path->junctions.back().p;
    }
    return ordered_extrusions;
}

// Mark the floating parts of each extrusion and start every closed loop at a supported point,
// the first loop at the start of its longest supported run, the next ones at the closest candidate.
FloatingThickPolylines resplit_order_loops(Point curr_point, const std::vector<const Arachne::ExtrusionLine *> &all_extrusions, const ExPolygons &floating_areas,
    const Polygons &sparse_polys, const coord_t default_width, const bool detect_floating)
{
    FloatingThickPolylines result;
    for (size_t idx = 0; idx < all_extrusions.size(); ++idx) {
        if (all_extrusions[idx]->empty())
            continue;
        ThickPolyline thick_polyline = Arachne::to_thick_polyline(*all_extrusions[idx]);
        bool is_self_intersect = false;
        if (detect_floating) {
            // The grid refers to the points, they have to outlive it. (Bambu Studio 2.9.2 builds the grid over a
            // temporary copy and tests it after the copy is gone, so there the outcome of this test is undefined.)
            const std::vector<Points> contours{ thick_polyline.points };
            EdgeGrid::Grid grid;
            grid.set_bbox(get_extents(static_cast<const Polyline &>(thick_polyline)));
            grid.create(contours, scaled<coord_t>(10.), ! all_extrusions[idx]->is_closed);
            if (grid.has_intersecting_edges())
                is_self_intersect = true;
        }
        FloatingThickPolyline thick_line_with_floating = detect_floating_line(thick_polyline, floating_areas, default_width, ! detect_floating || is_self_intersect);
        smooth_floating_line(thick_line_with_floating, scale_(2), scale_(2));
        if (! floating_areas.empty() && all_extrusions[idx]->is_closed && thick_line_with_floating.points.front() == thick_line_with_floating.points.back()) {
            int split_idx = 0;
            if (idx == 0)
                split_idx = get_best_loop_start(thick_line_with_floating.points, floating_areas, sparse_polys);
            else {
                double min_dist = std::numeric_limits<double>::max();
                for (int candidate : get_loop_start_candidates(thick_line_with_floating.points, floating_areas, sparse_polys)) {
                    const double dist = (curr_point - thick_line_with_floating.points[candidate]).cast<double>().norm();
                    if (min_dist > dist) {
                        min_dist  = dist;
                        split_idx = candidate;
                    }
                }
            }
            result.emplace_back(rebase_at(thick_line_with_floating, size_t(split_idx)));
        } else
            result.emplace_back(std::move(thick_line_with_floating));
        curr_point = result.back().last_point();
    }
    return result;
}

} // namespace

void FillFloatingConcentric::fill_surface_extrusion(const Surface *surface, const FillParams &params, ExtrusionEntitiesPtr &out)
{
    assert(this->print_config != nullptr && this->print_object_config != nullptr);

    FloatingThickPolylines floating_lines;
    for (ExPolygon &expolygon : this->no_overlap_expolygons) {
        const Point   bbox_size   = expolygon.contour.bounding_box().size();
        const coord_t min_spacing = params.flow.scaled_spacing();
        const coord_t loops_count = std::max(bbox_size.x(), bbox_size.y()) / min_spacing + 1;
        Polygons      polygons    = to_polygons(expolygon);

        // Multi-diameter: the thresholds of Arachne follow the nozzle that prints this fill.
        double nozzle_diameter = params.flow.nozzle_diameter();
        if (nozzle_diameter <= EPSILON)
            nozzle_diameter = *std::min_element(print_config->nozzle_diameter.values.begin(), print_config->nozzle_diameter.values.end());
        Arachne::WallToolPathsParams input_params;
        input_params.min_bead_width                   = 0.85 * nozzle_diameter;
        input_params.min_feature_size                 = 0.25 * nozzle_diameter;
        input_params.wall_transition_length           = 1.0 * nozzle_diameter;
        input_params.wall_transition_angle            = 10;
        input_params.wall_transition_filter_deviation = 0.25 * nozzle_diameter;
        input_params.wall_distribution_count          = 1;

        Arachne::WallToolPaths wallToolPaths(polygons, min_spacing, min_spacing, loops_count, 0, params.layer_height, input_params);

        std::vector<Arachne::VariableWidthLines>    loops = wallToolPaths.getToolPaths();
        std::vector<const Arachne::ExtrusionLine *> ordered_extrusions;
        {
            std::vector<Arachne::ExtrusionLine *> all_extrusions;
            for (Arachne::VariableWidthLines &loop : loops)
                for (Arachne::ExtrusionLine &wall : loop)
                    all_extrusions.emplace_back(&wall);
            ordered_extrusions = toplogic_sort_extruisons(all_extrusions);
        }

        const size_t first_idx = floating_lines.size();
        append(floating_lines, resplit_order_loops({ 0, 0 }, ordered_extrusions, this->lower_layer_unsupport_areas, this->lower_sparse_polys, min_spacing,
                                                   this->print_object_config->detect_floating_vertical_shell.value));

        // Clip the paths to prevent the extruder from getting exactly on the first point of the loop. Keep valid paths only.
        size_t j = first_idx;
        for (size_t i = first_idx; i < floating_lines.size(); ++i) {
            floating_lines[i].clip_end(this->loop_clipping);
            if (floating_lines[i].is_valid()) {
                if (j < i)
                    floating_lines[j] = std::move(floating_lines[i]);
                ++j;
            }
        }
        if (j < floating_lines.size())
            floating_lines.erase(floating_lines.begin() + int(j), floating_lines.end());
    }
    if (floating_lines.empty())
        return;

    const Flow new_flow = params.flow.with_spacing(float(this->spacing));
    ExtrusionEntityCollection *ecc = new ExtrusionEntityCollection();
    ecc->no_sort = true;

    const float tolerance = float(scale_(0.05));
    for (const FloatingThickPolyline &line : floating_lines) {
        ExtrusionPaths paths = floating_thick_polyline_to_extrusion_paths(line, params.extrusion_role, new_flow, tolerance);
        if (paths.empty())
            continue;
        if (paths.front().first_point() == paths.back().last_point())
            ecc->entities.emplace_back(new ExtrusionLoop(std::move(paths)));
        else
            for (ExtrusionPath &path : paths)
                ecc->entities.emplace_back(new ExtrusionPath(std::move(path)));
    }
    if (ecc->entities.empty())
        delete ecc;
    else
        out.push_back(ecc);
}

} // namespace Slic3r
