#include "TeardropHoles.hpp"

#include "libslic3r.h"
#include "Point.hpp"
#include "TriangleMesh.hpp"

#include <Eigen/Eigenvalues>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace Slic3r {

namespace {

// Steepest bend between two facets of one smooth wall: a cylinder of 8 facets bends by 45 degrees. Sharper edges only
// join walls where they run along the axis (the corners of a prism).
const double max_bend_cos = std::cos(50. * PI / 180.);
// A normal counts as square to the axis below this |n . axis|; an edge runs along it above this |e . axis|.
constexpr double axis_tolerance  = 0.06;
constexpr double along_tolerance = 0.998;
// A circle fits the wall when the rms distance of its vertices from the circle is below this share of the radius.
constexpr double fit_tolerance = 0.04;
// Cylinders spanning less of the circle are left out (single facets, small fillets).
constexpr double min_cover  = 0.15;
constexpr int    cover_bins = 72;
// A prism's walls close round the axis: the sum of their normals (by area) is below this share of their area. A U
// open on one side, or a groove, sums to a third or more.
constexpr double max_open = 0.15;
// The wall must run along its axis at least this far (mm) and this share of its size across.
constexpr double min_length       = 0.3;
constexpr double min_length_share = 0.125;
// A prism is only looked for along corners at least this long (mm).
constexpr double min_corner = 0.5;
// A wall facing down within this of straight down is a flat top.
const double flat_cos = std::cos(2. * PI / 180.);

// Convex hull, counter-clockwise (monotone chain).
std::vector<Vec2d> hull_of(std::vector<Vec2d> pts)
{
    std::sort(pts.begin(), pts.end(), [](const Vec2d &a, const Vec2d &b) { return a.x() < b.x() || (a.x() == b.x() && a.y() < b.y()); });
    pts.erase(std::unique(pts.begin(), pts.end(), [](const Vec2d &a, const Vec2d &b) { return (a - b).squaredNorm() < 1e-14; }), pts.end());
    if (pts.size() < 3)
        return pts;
    auto cross = [](const Vec2d &o, const Vec2d &a, const Vec2d &b) { return (a - o).x() * (b - o).y() - (a - o).y() * (b - o).x(); };
    std::vector<Vec2d> h(2 * pts.size());
    size_t             k = 0;
    for (size_t i = 0; i < pts.size(); ++i) {
        while (k >= 2 && cross(h[k - 2], h[k - 1], pts[i]) <= 0.)
            --k;
        h[k++] = pts[i];
    }
    for (size_t i = pts.size() - 1, t = k + 1; i-- > 0;) {
        while (k >= t && cross(h[k - 2], h[k - 1], pts[i]) <= 0.)
            --k;
        h[k++] = pts[i];
    }
    h.resize(k - 1);
    return h;
}

struct Mesh
{
    std::vector<Vec3d>   vertices;
    std::vector<Vec3i32> faces;
    std::vector<Vec3d>   normals;
    std::vector<double>  areas;
    std::vector<Vec3i32> neighbors; // across edge k: vertices k and k + 1
};

// The hole of a grown region, if it is one.
bool fit(const Mesh &m, const std::vector<int> &region, bool inward, bool open_below, StraightHole &out, std::array<bool, cover_bins> &bins)
{
    // the axis: the direction the normals do not vary in
    Matrix3d scatter = Matrix3d::Zero();
    for (int f : region)
        scatter += m.areas[f] * m.normals[f] * m.normals[f].transpose();
    const Vec3d axis      = Eigen::SelfAdjointEigenSolver<Matrix3d>(scatter).eigenvectors().col(0).normalized();
    const auto [up, side] = teardrop_frame(axis);

    std::vector<int> ids;
    for (int f : region)
        for (int k = 0; k < 3; ++k)
            ids.push_back(m.faces[f][k]);
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    std::vector<Vec2d> projected;
    double             t0 = 1e30, t1 = -1e30;
    for (int id : ids) {
        projected.emplace_back(m.vertices[id].dot(side), m.vertices[id].dot(up));
        const double t = m.vertices[id].dot(axis);
        t0 = std::min(t0, t), t1 = std::max(t1, t);
    }

    // a circle through the vertices (algebraic fit)
    Matrix3d ata = Matrix3d::Zero();
    Vec3d    atb = Vec3d::Zero();
    for (const Vec2d &p : projected) {
        const Vec3d row(2. * p.x(), 2. * p.y(), 1.);
        ata += row * row.transpose();
        atb += row * p.squaredNorm();
    }
    const Vec3d  sol = ata.ldlt().solve(atb);
    const double r2  = sol.z() + sol.x() * sol.x() + sol.y() * sol.y();
    bool         round = false;
    Vec2d        centre(sol.x(), sol.y());
    double       radius = 0.;
    if (r2 > 0.) {
        radius = std::sqrt(r2);
        double residual = 0.;
        for (const Vec2d &p : projected)
            residual += sqr((p - centre).norm() - radius);
        round = std::sqrt(residual / double(projected.size())) <= fit_tolerance * radius;
    }
    // A circle also runs through the corners of a regular prism (a square slot): round only where the normals turn
    // round the axis in many small steps.
    for (int f : region) {
        const Vec2d n(m.normals[f].dot(side), m.normals[f].dot(up));
        bins[std::min(cover_bins - 1, int((std::atan2(n.y(), n.x()) + PI) / (2. * PI) * cover_bins))] = true;
    }
    round = round && double(std::count(bins.begin(), bins.end(), true)) / cover_bins >= min_cover;
    // ... and only where every facet lies on the circle: a flat side (a D) has its ends on it, but its middle well inside
    for (size_t i = 0; round && i < region.size(); ++i) {
        const int   f = region[i];
        const Vec3d c = (m.vertices[m.faces[f][0]] + m.vertices[m.faces[f][1]] + m.vertices[m.faces[f][2]]) / 3.;
        round = (Vec2d(c.dot(side), c.dot(up)) - centre).norm() > 0.9 * radius;
    }
    std::vector<Vec2d> outline;
    if (!round) {
        outline = hull_of(projected);
        if (outline.size() < 3)
            return false;
        centre = Vec2d::Zero();
        for (const Vec2d &p : outline)
            centre += p;
        centre /= double(outline.size());
        for (Vec2d &p : outline)
            p -= centre;
    }

    // facing into the hole, and closed round the axis
    double facing = 0., area = 0.;
    Vec2d  sum    = Vec2d::Zero();
    double flat_lo = 1e30, flat_hi = -1e30; // sideways extent of the walls facing down into the hole
    for (int f : region) {
        const Vec3d c  = (m.vertices[m.faces[f][0]] + m.vertices[m.faces[f][1]] + m.vertices[m.faces[f][2]]) / 3.;
        const Vec2d n(m.normals[f].dot(side), m.normals[f].dot(up));
        facing += m.areas[f] * (centre - Vec2d(c.dot(side), c.dot(up))).dot(n);
        sum += m.areas[f] * n;
        area += m.areas[f];
        if ((inward ? -n.y() : n.y()) > flat_cos) // facing down into the hole (a negative volume faces out)
            for (int k = 0; k < 3; ++k) {
                const double x = m.vertices[m.faces[f][k]].dot(side);
                flat_lo = std::min(flat_lo, x), flat_hi = std::max(flat_hi, x);
            }
    }
    if ((facing > 0.) != inward)
        return false;
    if (round) {
        for (int k = 0; k < 64; ++k)
            outline.emplace_back(radius * std::cos(2. * PI * k / 64.), radius * std::sin(2. * PI * k / 64.));
    } else if (sum.norm() > max_open * area &&
               // open below only: its walls balance sideways and the open side faces down (a slot whose floor joins
               // others, as under a flange on pillars)
               !(open_below && std::abs(sum.x()) < max_open * area && (inward ? -sum.y() : sum.y()) > 0.)) {
        return false;
    }
    out.axis     = axis;
    out.centre   = centre.x() * side + centre.y() * up;
    out.outline  = std::move(outline);
    out.radius   = round ? radius : 0.;
    out.t0       = t0;
    out.t1       = t1;
    // a flat top: walls facing straight down over a quarter of the width at least (not the shallow top of an oval)
    out.flat_top = !round && flat_hi - flat_lo >= 0.25 * out.width();
    return true;
}

} // namespace

double StraightHole::width() const
{
    if (round())
        return 2. * radius;
    double lo = 1e30, hi = -1e30;
    for (const Vec2d &p : outline)
        lo = std::min(lo, p.x()), hi = std::max(hi, p.x());
    return hi - lo;
}

double StraightHole::top_at(double s) const
{
    double top = -1e30;
    for (size_t k = 0; k < outline.size(); ++k) {
        const Vec2d &a = outline[k], &b = outline[(k + 1) % outline.size()];
        if ((a.x() - s) * (b.x() - s) <= 0. && a.x() != b.x())
            top = std::max(top, a.y() + (b.y() - a.y()) * (s - a.x()) / (b.x() - a.x()));
        else if (a.x() == s)
            top = std::max(top, a.y());
    }
    return top;
}

std::vector<StraightHole> find_straight_holes(const indexed_triangle_set &its, const Transform3d &trafo, bool inward, double max_width)
{
    Mesh         m;
    const size_t num_faces = its.indices.size();
    m.faces                = its.indices;
    m.vertices.resize(its.vertices.size());
    for (size_t i = 0; i < m.vertices.size(); ++i)
        m.vertices[i] = trafo * its.vertices[i].cast<double>();
    // a mirroring transformation turns the facets inside out
    const double flip = trafo.linear().determinant() < 0. ? -1. : 1.;
    m.normals.resize(num_faces);
    m.areas.resize(num_faces);
    for (size_t f = 0; f < num_faces; ++f) {
        const Vec3i32 &t = m.faces[f];
        const Vec3d    n = (m.vertices[t[1]] - m.vertices[t[0]]).cross(m.vertices[t[2]] - m.vertices[t[0]]) * flip;
        m.areas[f]       = 0.5 * n.norm();
        m.normals[f]     = m.areas[f] > 0. ? Vec3d(n.normalized()) : Vec3d::Zero();
    }
    m.neighbors = its_face_neighbors(its);
    auto edge_dir = [&m](int f, int k) {
        return Vec3d((m.vertices[m.faces[f][(k + 1) % 3]] - m.vertices[m.faces[f][k]]).normalized());
    };

    struct Found { StraightHole hole; double area; std::array<bool, cover_bins> bins; };
    std::vector<Found>              found;
    // 1: taken by a hole; 2: in the region being grown; 3: in a smooth wall that is no hole (free for prisms)
    std::vector<char>               seen(num_faces, 0);
    std::vector<std::vector<Vec3d>> tried(num_faces); // axes a prism grown over the face failed with
    std::vector<int>                stack;
    // The facets round `axis` connected to seed: square to it, across smooth bends, flat walls split into triangles,
    // and corners along it.
    // Prisms only: growth stops (an empty region) where the region gets wider than max_width across the axis, or four
    // times that high: no hole it could be is wide enough to count, and a large mesh is not grown over and over.
    auto grow = [&](int seed, Vec3d axis, bool skip_floors) {
        std::vector<int> region{seed};
        Matrix3d         scatter = m.normals[seed] * m.normals[seed].transpose();
        const auto [up, side]    = teardrop_frame(axis);
        const Vec3d  origin      = m.vertices[m.faces[seed][0]];
        double       lo_s = 0., hi_s = 0., lo_u = 0., hi_u = 0.;
        bool         too_big = false;
        std::vector<int> visited{seed};
        seen[seed] = 2;
        stack.assign(1, seed);
        while (!stack.empty() && !too_big) {
            const int f = stack.back();
            stack.pop_back();
            for (int k = 0; k < 3 && !too_big; ++k) {
                const int g = m.neighbors[f][k];
                if (g < 0 || seen[g] || m.areas[g] <= 0. || std::abs(m.normals[g].dot(axis)) > axis_tolerance)
                    continue;
                if (m.normals[f].dot(m.normals[g]) < max_bend_cos && std::abs(edge_dir(f, k).dot(axis)) < along_tolerance)
                    continue;
                // a floor facing up into the hole (out of a negative volume: down) may be shared by several holes
                if (skip_floors && (inward ? 1. : -1.) * m.normals[g].dot(up) > flat_cos)
                    continue;
                seen[g] = 2;
                region.push_back(g);
                stack.push_back(g);
                if (skip_floors) {
                    for (int j = 0; j < 3; ++j) {
                        const Vec3d d = m.vertices[m.faces[g][j]] - origin;
                        lo_s = std::min(lo_s, d.dot(side)), hi_s = std::max(hi_s, d.dot(side));
                        lo_u = std::min(lo_u, d.dot(up)), hi_u = std::max(hi_u, d.dot(up));
                    }
                    too_big = hi_s - lo_s > max_width || hi_u - lo_u > 4. * max_width;
                }
                scatter += m.normals[g] * m.normals[g].transpose();
                if (region.size() % 16 == 0) {
                    const Vec3d refined = Eigen::SelfAdjointEigenSolver<Matrix3d>(scatter).eigenvectors().col(0);
                    axis                = refined.dot(axis) > 0. ? refined : Vec3d(-refined);
                }
            }
        }
        for (int f : region)
            seen[f] = 0;
        if (too_big)
            for (int f : region)
                tried[f].push_back(axis);
        return too_big ? std::vector<int>() : region;
    };
    auto accept = [&](const std::vector<int> &region) {
        Found h{{}, 0., {}};
        if (region.size() < 3 || !fit(m, region, inward, false, h.hole, h.bins))
            return false;
        for (int f : region) {
            h.area += m.areas[f];
            seen[f] = 1;
        }
        found.push_back(std::move(h));
        return true;
    };
    // First the walls with smooth bends (cylinders and rounded shapes), then prisms from their corners on what is left:
    // every edge of a mesh stands square to the normals of its two facets, so a corner proposes its own direction as an
    // axis, also where it is no corner along a hole (the rim at its end).
    for (size_t seed = 0; seed < num_faces; ++seed) {
        if (seen[seed] || m.areas[seed] <= 0.)
            continue;
        for (int k = 0; k < 3; ++k) {
            const int g = m.neighbors[seed][k];
            if (g < 0 || m.areas[g] <= 0.)
                continue;
            const double c = m.normals[seed].dot(m.normals[g]);
            if (c > max_bend_cos && c < 0.9999) {
                const std::vector<int> region = grow(int(seed), m.normals[seed].cross(m.normals[g]).normalized(), false);
                if (!accept(region))
                    for (int f : region)
                        seen[f] = 3; // a smooth wall that is no hole: not again in this pass, free for prisms
                break;
            }
        }
    }
    for (char &s3 : seen)
        if (s3 == 3)
            s3 = 0;
    // A box is a prism along each of its three edges: of the prisms sharing facets, the most tube-like one (longest for
    // its width) is the hole.
    struct Candidate { std::vector<int> region; Found found; double slenderness; };
    std::vector<Candidate> candidates;
    for (size_t seed = 0; seed < num_faces; ++seed) {
        if (seen[seed] || m.areas[seed] <= 0.)
            continue;
        for (int k = 0; k < 3; ++k) {
            const int g = m.neighbors[seed][k];
            if (g < 0 || seen[g] || m.areas[g] <= 0.)
                continue;
            const double c = m.normals[seed].dot(m.normals[g]);
            if (c >= max_bend_cos || c < -0.9999)
                continue;
            // a corner along a prism runs along its wall; short edges are rims and facets of round walls
            const Vec3i32 &t = m.faces[seed];
            if ((m.vertices[t[(k + 1) % 3]] - m.vertices[t[k]]).norm() < min_corner)
                continue;
            const Vec3d axis = edge_dir(int(seed), k);
            if (std::any_of(tried[seed].begin(), tried[seed].end(), [&axis](const Vec3d &a) { return std::abs(a.dot(axis)) > along_tolerance; }))
                continue;
            std::vector<int> region = grow(int(seed), axis, true);
            for (int f : region)
                tried[f].push_back(axis);
            Found h{{}, 0., {}};
            if (region.size() >= 3 && fit(m, region, inward, true, h.hole, h.bins)) {
                for (int f : region)
                    h.area += m.areas[f];
                const double slenderness = (h.hole.t1 - h.hole.t0) / std::max(h.hole.width(), 1e-6);
                candidates.push_back({std::move(region), std::move(h), slenderness});
            }
        }
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate &a, const Candidate &b) { return a.slenderness > b.slenderness; });
    for (Candidate &c : candidates)
        if (std::none_of(c.region.begin(), c.region.end(), [&seen](int f) { return seen[f] != 0; })) {
            for (int f : c.region)
                seen[f] = 1;
            found.push_back(std::move(c.found));
        }

    // round regions on one cylinder (a hole interrupted by a window or a cross hole): one hole over their extent
    std::sort(found.begin(), found.end(), [](const Found &a, const Found &b) { return a.area > b.area; });
    std::vector<Found> merged;
    for (const Found &r : found) {
        bool joined = false;
        for (Found &h : merged) {
            if (!r.hole.round() || !h.hole.round())
                continue;
            const double along = r.hole.axis.dot(h.hole.axis);
            if (std::abs(std::abs(along) - 1.) > 1e-3 || std::abs(r.hole.radius - h.hole.radius) > 0.02 * h.hole.radius)
                continue;
            Vec3d d = r.hole.centre - h.hole.centre;
            d -= d.dot(h.hole.axis) * h.hole.axis;
            if (d.norm() > 0.05 * h.hole.radius)
                continue;
            // the extent of r measured along h's axis from h's centre
            const double shift = (r.hole.centre - h.hole.centre).dot(h.hole.axis);
            const double a = shift + along * r.hole.t0, b = shift + along * r.hole.t1;
            h.hole.t0 = std::min(h.hole.t0, std::min(a, b));
            h.hole.t1 = std::max(h.hole.t1, std::max(a, b));
            joined    = true;
            break;
        }
        if (!joined)
            merged.push_back(r);
    }
    // A wall running some way along its axis: a strip one facet wide is no hole (a meridian of a sphere).
    std::vector<StraightHole> out;
    for (const Found &h : merged)
        if (h.hole.t1 - h.hole.t0 >= std::max(min_length, min_length_share * h.hole.width()))
            out.push_back(h.hole);
    return out;
}

std::pair<Vec3d, Vec3d> teardrop_frame(const Vec3d &axis)
{
    Vec3d up = Vec3d::UnitZ() - axis.z() * axis;
    if (up.norm() < 1e-9)
        up = axis.cross(std::abs(axis.x()) < 0.9 ? Vec3d::UnitX() : Vec3d::UnitY());
    up.normalize();
    return {up, up.cross(axis)};
}

std::vector<Vec2d> teardrop_outline(const StraightHole &hole, double sin_phi, double raise, double margin)
{
    // the outline grown by margin: Minkowski sum with an octagon
    std::vector<Vec2d> pts;
    for (const Vec2d &p : hole.outline)
        for (int k = 0; k < 8; ++k)
            pts.emplace_back(p + margin * Vec2d(std::cos(PI * k / 4.), std::sin(PI * k / 4.)));
    if (sin_phi < 1.) {
        // the roof sides touch the outline from above at phi from up; the tip where they meet, raised
        const double cos_phi = std::sqrt(1. - sqr(sin_phi));
        double       c_right = -1e30, c_left = -1e30;
        for (const Vec2d &p : pts) {
            c_right = std::max(c_right, cos_phi * p.x() + sin_phi * p.y());
            c_left  = std::max(c_left, -cos_phi * p.x() + sin_phi * p.y());
        }
        pts.emplace_back((c_right - c_left) / (2. * cos_phi), (c_right + c_left) / (2. * sin_phi) + raise);
    }
    return hull_of(std::move(pts));
}

indexed_triangle_set extrude_outline(const StraightHole &hole, std::vector<Vec2d> outline, double t0, double t1, double s0, double s1)
{
    const auto [up, side] = teardrop_frame(hole.axis);
    // between s0 and s1 sideways: the convex outline clipped by two half planes
    for (const auto &[limit, sign] : {std::pair{s0, 1.}, std::pair{s1, -1.}}) {
        if (std::abs(limit) > 1e8)
            continue;
        std::vector<Vec2d> clipped;
        for (size_t k = 0; k < outline.size(); ++k) {
            const Vec2d &a = outline[k], &b = outline[(k + 1) % outline.size()];
            const double da = sign * (a.x() - limit), db = sign * (b.x() - limit);
            if (da >= 0.)
                clipped.push_back(a);
            if ((da >= 0.) != (db >= 0.))
                clipped.push_back(a + (b - a) * (da / (da - db)));
        }
        outline.swap(clipped);
    }
    if (outline.size() < 3 || t1 <= t0)
        return {};

    indexed_triangle_set out;
    const int n = int(outline.size());
    for (double t : {t0, t1})
        for (const Vec2d &p : outline)
            out.vertices.emplace_back((hole.centre + p.x() * side + p.y() * up + t * hole.axis).cast<float>());
    // caps: fans of the convex outline; sides: two triangles per edge
    for (int k = 1; k + 1 < n; ++k) {
        out.indices.emplace_back(0, k + 1, k);
        out.indices.emplace_back(n, n + k, n + k + 1);
    }
    for (int k = 0; k < n; ++k) {
        const int j = (k + 1) % n;
        out.indices.emplace_back(k, j, n + j);
        out.indices.emplace_back(k, n + j, n + k);
    }
    // outward facets: flip if they face in
    if (its_volume(out) < 0.)
        for (Vec3i32 &f : out.indices)
            std::swap(f[1], f[2]);
    return out;
}

} // namespace Slic3r
