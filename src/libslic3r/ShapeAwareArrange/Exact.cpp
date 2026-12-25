#include "Exact.hpp"

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Geometry/ConvexHull.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

namespace Slic3r { namespace arrangement { namespace shape_aware { namespace detail {

coord_t certify_tolerance() { return scaled(0.001); }

Rings to_rings(const ExPolygons &shape)
{
    Rings r;
    r.rings = to_polygons(shape);
    r.bb    = get_extents(r.rings);
    return r;
}

Rings to_rings(const Polygon &hull)
{
    Rings r;
    r.rings = {hull};
    r.bb    = get_extents(hull);
    return r;
}

Rings translated(const Rings &r, const Point &t)
{
    Rings out = r;
    for (Polygon &p : out.rings)
        p.translate(t);
    out.bb.translate(t.x(), t.y());
    return out;
}

namespace {

// Distance along +dir from point v to segment (p, q), with dir an axis direction, or NO_CONTACT.
// `axis` is the travel axis, `sign` its direction.
coord_t ray_to_segment(const Point &v, const Point &p, const Point &q, int axis, int sign)
{
    const int     o  = 1 - axis;
    const coord_t vo = v[o], va = v[axis];
    const coord_t po = p[o], qo = q[o];
    if (vo < std::min(po, qo) || vo > std::max(po, qo))
        return NO_CONTACT;
    double hit;
    if (po == qo) {
        // Segment parallel to the travel: its nearest end ahead of v.
        const coord_t a = p[axis], b = q[axis];
        const coord_t ahead = sign > 0 ? std::min(a, b) : std::max(a, b);
        const coord_t far_end = sign > 0 ? std::max(a, b) : std::min(a, b);
        if ((far_end - va) * sign < 0)
            return NO_CONTACT;
        hit = double((ahead - va) * sign < 0 ? va : ahead);
    } else
        hit = double(p[axis]) + double(q[axis] - p[axis]) * double(vo - po) / double(qo - po);
    const double d = (hit - double(va)) * sign;
    if (d < -0.5)
        return NO_CONTACT;
    return std::max<coord_t>(0, coord_t(std::floor(d)));
}

coord_t rays(const Rings &from, const Rings &to, int axis, int sign, coord_t best)
{
    for (const Polygon &pf : from.rings)
        for (const Point &v : pf.points) {
            // Only edges of `to` level with v along the other axis can be hit.
            const int o = 1 - axis;
            if (v[o] < to.bb.min[o] || v[o] > to.bb.max[o])
                continue;
            for (const Polygon &pt : to.rings) {
                const size_t n = pt.points.size();
                for (size_t k = 0; k < n; ++k) {
                    const coord_t d = ray_to_segment(v, pt.points[k], pt.points[(k + 1) % n], axis, sign);
                    if (d < best)
                        best = d;
                }
            }
        }
    return best;
}

} // namespace

coord_t slide_distance(const Rings &moving, const Rings &fixed, int axis, int sign)
{
    // Nothing to meet when fixed lies outside the band moving sweeps, or wholly behind it.
    const int o = 1 - axis;
    if (moving.bb.max[o] < fixed.bb.min[o] || moving.bb.min[o] > fixed.bb.max[o])
        return NO_CONTACT;
    if (sign < 0 ? fixed.bb.min[axis] > moving.bb.max[axis] : fixed.bb.max[axis] < moving.bb.min[axis])
        return NO_CONTACT;
    coord_t best = rays(moving, fixed, axis, sign, NO_CONTACT);
    return rays(fixed, moving, axis, -sign, best);
}

coord_t slide_distance_in_circle(const Polygon &hull, const Point &center, double radius, int axis, int sign)
{
    const int o    = 1 - axis;
    double    best = double(NO_CONTACT);
    for (const Point &v : hull.points) {
        const double off = double(v[o] - center[o]);
        const double r2  = radius * radius - off * off;
        if (r2 < 0.)
            return 0;
        // Travel until v reaches the circle along the axis.
        const double edge = double(center[axis]) + sign * std::sqrt(r2);
        best              = std::min(best, (edge - double(v[axis])) * sign);
    }
    return best <= 0. ? 0 : coord_t(std::floor(best));
}

ExPolygons certify_shrunk(const ExPolygons &shape) { return offset_ex(shape, -float(certify_tolerance())); }

bool overlaps(const ExPolygons &a, const BoundingBox &abb, const ExPolygons &b_shrunk, const BoundingBox &bbb)
{
    if (!abb.overlap(bbb) || b_shrunk.empty())
        return false;
    return !intersection_ex(a, b_shrunk).empty();
}

bool overlaps(const Polygon &hull, const ExPolygons &b_shrunk, const BoundingBox &bbb)
{
    if (!get_extents(hull).overlap(bbb) || b_shrunk.empty())
        return false;
    return !intersection_ex(ExPolygons{ExPolygon(hull)}, b_shrunk).empty();
}

double outline_distance(const ExPolygons &a, const ExPolygons &b, double need)
{
    const Lines la = to_lines(a), lb = to_lines(b);
    double      best = std::numeric_limits<double>::max();
    for (const Line &x : la) {
        // Segments of b farther than the best so far from x's bounding box cannot get closer.
        const BoundingBox xb = BoundingBox(Points{x.a, x.b});
        for (const Line &y : lb) {
            const double gx = double(std::max<coord_t>({0, xb.min.x() - std::max(y.a.x(), y.b.x()), std::min(y.a.x(), y.b.x()) - xb.max.x()}));
            const double gy = double(std::max<coord_t>({0, xb.min.y() - std::max(y.a.y(), y.b.y()), std::min(y.a.y(), y.b.y()) - xb.max.y()}));
            if (gx >= best || gy >= best)
                continue;
            Point ip;
            if (x.intersection(y, &ip))
                return 0.;
            const double d = std::min({x.distance_to(y.a), x.distance_to(y.b), y.distance_to(x.a), y.distance_to(x.b)});
            if (d < best) {
                best = d;
                if (best < need)
                    return best;
            }
        }
    }
    return best;
}

Polygon hull_of(const ExPolygons &shape) { return Geometry::convex_hull(shape); }

double min_area_bbox_angle(const Polygon &hull)
{
    const size_t n = hull.points.size();
    if (n < 3)
        return 0.;
    double best = std::numeric_limits<double>::max(), best_angle = 0.;
    for (size_t k = 0; k < n; ++k) {
        const Vec2d  e = (hull.points[(k + 1) % n] - hull.points[k]).cast<double>();
        if (e.squaredNorm() <= 0.)
            continue;
        const double angle = -std::atan2(e.y(), e.x());
        const double c = std::cos(angle), s = std::sin(angle);
        double       x0 = 1e300, x1 = -1e300, y0 = 1e300, y1 = -1e300;
        for (const Point &p : hull.points) {
            const double x = c * double(p.x()) - s * double(p.y()), y = s * double(p.x()) + c * double(p.y());
            x0 = std::min(x0, x), x1 = std::max(x1, x), y0 = std::min(y0, y), y1 = std::max(y1, y);
        }
        const double area = (x1 - x0) * (y1 - y0);
        if (area < best * (1. - 1e-9)) {
            best       = area;
            best_angle = angle;
        }
    }
    return best_angle;
}

std::vector<double> hull_edge_angles(const Polygon &hull, size_t count)
{
    const size_t                        n = hull.points.size();
    std::vector<std::pair<double, double>> edges; // length, angle
    for (size_t k = 0; k < n; ++k) {
        const Vec2d e = (hull.points[(k + 1) % n] - hull.points[k]).cast<double>();
        if (e.squaredNorm() > 0.)
            edges.emplace_back(e.norm(), -std::atan2(e.y(), e.x()));
    }
    std::stable_sort(edges.begin(), edges.end(), [](const auto &l, const auto &r) { return l.first > r.first; });
    std::vector<double> out;
    for (size_t k = 0; k < edges.size() && k < count; ++k)
        out.push_back(edges[k].second);
    return out;
}

ExPolygons dilate(const ExPolygons &shape, coord_t delta)
{
    if (delta <= 0)
        return shape;
    // Round joins put every vertex on the true offset, so chords cut inside it by at most the arc.
    return offset_ex(shape, float(delta), jtRound, double(dilate_arc()));
}

coord_t dilate_arc() { return scaled(0.01); }

coord_t spacing_tolerance() { return 2 * dilate_arc() + certify_tolerance(); }

}}}} // namespace Slic3r::arrangement::shape_aware::detail
