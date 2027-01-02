// Shape-aware Fill bed: copies of one item packed as densely as they go. Compares a plain greedy
// fill with Bravais lattices of one copy and of interlocking pairs (the copy and the copy turned by
// 180 degrees, where both angles are allowed), whose basis vectors come from exact slides, each topped
// up by a greedy fill of the margins and holes left over. A copy with supports keeps its convex hull
// apart from the others, so its lattices are built on hulls.
//
// The grids of bounding boxes the convex hull fill lays out past 100 copies compete too, so the result
// never holds fewer copies than that grid. The convex hull fill of up to 100 copies is not run here: it
// needs the job's speculative copies, and FillBedJob falls back to it whenever this fails. Every copy
// of every candidate is certified on placement, and the result is checked by verify().

#include "Engine.hpp"
#include "Exact.hpp"
#include "Layout.hpp"
#include "Raster.hpp"
#include "Scene.hpp"

#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Geometry/ConvexHull.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/ShapeAwareArrange.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <limits>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace Slic3r { namespace arrangement { namespace shape_aware {

using namespace detail;

namespace {

// Copies of the template at fixed offsets from a lattice point, kept apart by Layer H when `hull`.
struct Motif
{
    std::vector<std::pair<const Pose *, Point>> parts;
    BoundingBox                                 bb;
    bool                                        hull = false;
};

const Rings &rings_of(const Pose &p, bool hull) { return hull ? p.hull_rings : p.rings; }
const BoundingBox &bb_of(const Pose &p, bool hull) { return hull ? p.hull_bb : p.bb; }

struct Basis
{
    Vec2d  v1, v2;
    double cell_area = 0.; // per copy
};

struct Candidate
{
    double                                      area_per_copy = 0.;
    Motif                                       motif;
    Basis                                       basis;
};

using Copies = std::vector<std::pair<const Pose *, Point>>;

Motif single(const Pose &p, bool hull)
{
    Motif m;
    m.parts.emplace_back(&p, Point(0, 0));
    m.bb   = bb_of(p, hull);
    m.hull = hull;
    return m;
}

coord_t motif_slide(const Motif &m, const Point &at, const Point &other, int axis, int sign)
{
    coord_t best = NO_CONTACT;
    for (const auto &[pa, oa] : m.parts) {
        const Rings a = translated(rings_of(*pa, m.hull), oa + at);
        for (const auto &[pb, ob] : m.parts)
            best = std::min(best, slide_distance(a, translated(rings_of(*pb, m.hull), ob + other), axis, sign));
    }
    return best;
}

// Whether pose a at ta overlaps pose b at tb, by Layer H when `hull`, else by Layer T.
bool parts_overlap(const Pose &a, const Point &ta, const Pose &b, const Point &tb, bool hull)
{
    const Point rel = ta - tb;
    BoundingBox abb = bb_of(a, hull);
    abb.translate(rel);
    if (!abb.overlap(bb_of(b, hull)))
        return false;
    if (hull) {
        Polygon h = a.hull;
        h.translate(rel);
        return overlaps(h, b.hull_shrunk, b.hull_bb);
    }
    ExPolygons d = a.dil;
    translate(d, rel);
    return overlaps(d, abb, b.shrunk, b.bb);
}

bool motif_overlaps(const Motif &m, const Point &offset)
{
    for (const auto &[pa, oa] : m.parts)
        for (const auto &[pb, ob] : m.parts)
            if (parts_overlap(*pa, oa, *pb, ob + offset, m.hull))
                return true;
    return false;
}

// A lattice basis with v1 along `a`: v1 the tightest step of a row, v2 the offset of the next row
// that sits lowest on it, sampled along the row and refined, then checked against several rows.
std::optional<Basis> lattice_basis(const Motif &m, int a, const Budget &budget)
{
    const int     b = 1 - a;
    const coord_t W = m.bb.size()[a], H = m.bb.size()[b];
    const coord_t margin = scaled(1.);
    Point         start(0, 0);
    start[a]        = W + margin;
    const coord_t d = motif_slide(m, start, Point(0, 0), a, -1);
    if (d >= NO_CONTACT)
        return std::nullopt;
    const coord_t v1 = start[a] - d + SLIDE_BACKOFF;
    if (v1 <= 0)
        return std::nullopt;
    const int K = int(W / v1) + 2;
    auto height_at = [&](coord_t s) {
        Point row(0, 0);
        row[a]       = s;
        row[b]       = H + margin;
        coord_t best = NO_CONTACT;
        for (int k = -K; k <= K; ++k) {
            Point u(0, 0);
            u[a] = coord_t(k) * v1;
            best = std::min(best, motif_slide(m, row, u, b, -1));
        }
        return best >= NO_CONTACT ? row[b] : row[b] - best + SLIDE_BACKOFF;
    };
    const int samples = 12;
    coord_t   best_s = 0, best_h = height_at(0);
    for (int k = 1; k < samples && !budget.expired(); ++k) {
        const coord_t s = coord_t(k) * v1 / samples;
        const coord_t h = height_at(s);
        if (h < best_h)
            best_s = s, best_h = h;
    }
    for (coord_t step = v1 / (2 * samples); step > scaled(0.01) && !budget.expired(); step /= 2)
        for (coord_t s : {best_s - step, best_s + step}) {
            const coord_t w = ((s % v1) + v1) % v1;
            const coord_t h = height_at(w);
            if (h < best_h)
                best_s = w, best_h = h;
        }
    if (best_h <= 0)
        return std::nullopt;

    Basis basis;
    basis.v1    = Vec2d::Zero();
    basis.v2    = Vec2d::Zero();
    basis.v1[a] = double(v1);
    basis.v2[a] = double(best_s);
    basis.v2[b] = double(best_h);
    // Interlocking rows may reach further than the next one: check every row the motif spans.
    const int J = int(H / best_h) + 1;
    for (int j = 0; j <= J; ++j)
        for (int i = -K - j; i <= K + j; ++i) {
            if (j == 0 && i <= 0)
                continue;
            const Vec2d o = double(i) * basis.v1 + double(j) * basis.v2;
            if (motif_overlaps(m, Point(coord_t(std::llround(o.x())), coord_t(std::llround(o.y())))))
                return std::nullopt;
        }
    basis.cell_area = double(v1) * double(best_h) / double(m.parts.size());
    return basis;
}

// Pairs of the copy at angle and turned by 180 degrees, slid together from the four sides at a few
// offsets, the best by the area of their bounding box and of their hull.
std::vector<Motif> dimers(const Pose &p, const Pose &q, bool hull)
{
    const BoundingBox &pbb = bb_of(p, hull), &qbb = bb_of(q, hull);
    std::vector<std::pair<double, Motif>> by_box, by_hull;
    for (int a = 0; a < 2; ++a)
        for (int sign : {-1, 1}) {
            const int     b    = 1 - a;
            const coord_t span = pbb.size()[b] + qbb.size()[b];
            for (int k = 0; k < 8; ++k) {
                Point off(0, 0);
                off[b] = pbb.min[b] - qbb.max[b] + coord_t(k + 1) * span / 9;
                off[a] = sign > 0 ? pbb.max[a] - qbb.min[a] + scaled(1.) : pbb.min[a] - qbb.max[a] - scaled(1.);
                Motif m;
                m.hull  = hull;
                m.parts = {{&p, Point(0, 0)}, {&q, off}};
                const coord_t d = slide_distance(translated(rings_of(q, hull), off), rings_of(p, hull), a, -sign);
                if (d >= NO_CONTACT)
                    continue;
                m.parts[1].second[a] -= sign * (d - SLIDE_BACKOFF);
                BoundingBox qb = qbb;
                qb.translate(m.parts[1].second);
                m.bb = pbb;
                m.bb.merge(qb);
                Polygons both{p.hull, q.hull};
                both.back().translate(m.parts[1].second);
                by_box.emplace_back(m.bb.area(), m);
                by_hull.emplace_back(std::abs(Geometry::convex_hull(both).area()), m);
            }
        }
    // Antiparallel hull edges laid against each other, ends or middles aligned: how a part and its
    // turned copy close into a parallelogram.
    auto add = [&](const Point &off) {
        if (parts_overlap(q, off, p, Point(0, 0), hull))
            return;
        Motif m;
        m.hull  = hull;
        m.parts = {{&p, Point(0, 0)}, {&q, off}};
        BoundingBox qb = qbb;
        qb.translate(off);
        m.bb = pbb;
        m.bb.merge(qb);
        Polygons both{p.hull, q.hull};
        both.back().translate(off);
        by_box.emplace_back(m.bb.area(), m);
        by_hull.emplace_back(std::abs(Geometry::convex_hull(both).area()), m);
    };
    const Points &ph = p.hull.points, &qh = q.hull.points;
    std::vector<size_t> edges(ph.size());
    for (size_t i = 0; i < ph.size(); ++i)
        edges[i] = i;
    auto len = [&](size_t i) { return (ph[(i + 1) % ph.size()] - ph[i]).cast<double>().norm(); };
    std::stable_sort(edges.begin(), edges.end(), [&](size_t a, size_t b) { return len(a) > len(b); });
    if (edges.size() > 6)
        edges.resize(6);
    for (size_t i : edges) {
        const Point  p0 = ph[i], p1 = ph[(i + 1) % ph.size()];
        const Vec2d  dp = (p1 - p0).cast<double>();
        // Outward for a counter-clockwise hull.
        const Vec2d  n  = Vec2d(dp.y(), -dp.x()).normalized();
        const Point  back(coord_t(std::llround(n.x() * SLIDE_BACKOFF)), coord_t(std::llround(n.y() * SLIDE_BACKOFF)));
        for (size_t j = 0; j < qh.size(); ++j) {
            const Point q0 = qh[j], q1 = qh[(j + 1) % qh.size()];
            const Vec2d dq = (q1 - q0).cast<double>();
            if (dp.dot(dq) >= 0. || std::abs(dp.x() * dq.y() - dp.y() * dq.x()) > 1e-3 * dp.norm() * dq.norm())
                continue;
            add(p1 - q0 + back);
            add(p0 - q1 + back);
            add(Point((p0 + p1) / 2 - (q0 + q1) / 2) + back);
        }
    }
    auto top = [](std::vector<std::pair<double, Motif>> &v, size_t n) {
        std::stable_sort(v.begin(), v.end(), [](const auto &l, const auto &r) { return l.first < r.first; });
        if (v.size() > n)
            v.resize(n);
    };
    top(by_box, 4);
    top(by_hull, 4);
    std::vector<Motif> out;
    for (auto *v : {&by_box, &by_hull})
        for (auto &e : *v)
            out.push_back(e.second);
    return out;
}

// The copies of a lattice that fit, at the best of a few phases of its origin.
Copies lattice_copies(const Scene &sc, const Placer &pl, const Layout &empty, const Motif &m, const Basis &basis, size_t limit, int phases)
{
    const BoundingBox &bed = sc.bed().bb;
    const Vec2d        v1 = basis.v1, v2 = basis.v2;
    // v1 lies along one axis and v2 has a positive component along the other.
    const int    a  = std::abs(v1.x()) > 0. ? 0 : 1, b = 1 - a;
    Copies       best;
    for (int fy = 0; fy < phases; ++fy)
        for (int fx = 0; fx < phases; ++fx) {
            pl.check_cancel();
            if (pl.budget().expired())
                return best;
            const Vec2d o = (bed.min - m.bb.min).cast<double>() + (double(fx) / phases) * v1 + (double(fy) / phases) * v2;
            Copies      got;
            const double jlo = std::floor((double(bed.min[b]) - double(m.bb.max[b]) - o[b]) / v2[b]) - 1;
            const double jhi = std::ceil((double(bed.max[b]) - double(m.bb.min[b]) - o[b]) / v2[b]) + 1;
            for (double j = jlo; j <= jhi && got.size() < limit; ++j) {
                const Vec2d row  = o + j * v2;
                const double ilo = std::floor((double(bed.min[a]) - double(m.bb.max[a]) - row[a]) / v1[a]) - 1;
                const double ihi = std::ceil((double(bed.max[a]) - double(m.bb.min[a]) - row[a]) / v1[a]) + 1;
                for (double i = ilo; i <= ihi && got.size() < limit; ++i) {
                    const Vec2d p  = row + i * v1;
                    const Point pt(coord_t(std::llround(p.x())), coord_t(std::llround(p.y())));
                    for (const auto &[pose, off] : m.parts)
                        if (got.size() < limit && pl.certify(empty, 0, 0, *pose, pt + off, false, false))
                            got.emplace_back(pose, pt + off);
                }
            }
            if (got.size() > best.size())
                best = std::move(got);
        }
    return best;
}

// Adds a placed copy's cells to the forbidden anchors of a pose: anchors whose mask meets them.
void forbid(Bitmap &f, const Mask &cells, const Mask &mask)
{
    for (size_t r = 0; r < cells.rows.size(); ++r) {
        const int y = cells.j0 + int(r);
        for (size_t k = 0; k < mask.rows.size(); ++k) {
            const int j = y - (mask.j0 + int(k)) - f.oy;
            if (j < 0 || j >= f.height())
                continue;
            for (const Run &c : cells.rows[r])
                for (const Run &m : mask.rows[k])
                    f.set_range(j, c.a - m.b - f.ox, c.b - m.a - f.ox);
        }
    }
}

// Greedy fill of plate 0 with copies from `next` on, on top of what the layout holds.
void greedy(const Scene &sc, const Placer &pl, Layout &l, size_t next, const std::vector<double> &angles)
{
    const Item  &it = sc.items().front();
    const Grid  &g  = sc.grid();
    PlateState  &ps = pl.plate_state(l, 0);
    const Board &hb = sc.hboard(0, it, false);
    std::vector<const Pose *> poses;
    std::vector<Bitmap>       free_maps;
    for (double a : angles) {
        const Pose &pose = it.poses->get(a);
        if (pose.mt.empty())
            continue;
        poses.push_back(&pose);
        free_maps.push_back(forbidden_anchors(pl.layers(it, pose, ps, hb), g.w, g.h));
    }
    bool raster = true;
    while (next < sc.items().size()) {
        pl.check_cancel();
        if (pl.budget().expired())
            break;
        Placer::Candidate c;
        if (raster) {
            Placer::Shortlist list;
            for (size_t k = 0; k < poses.size(); ++k)
                pl.scan(free_maps[k], *poses[k], ps, list);
            c = pl.refine(l, int(next), 0, list, false);
            if (!c.found)
                raster = false;
        }
        if (!c.found)
            c = pl.exact_search(l, int(next), 0, angles, false);
        if (!c.found)
            break;
        pl.commit(l, int(next), 0, *c.pose, c.t, false);
        // Copies keep apart by Layer H when they have supports, else by Layer T.
        for (size_t k = 0; k < poses.size(); ++k)
            forbid(free_maps[k], it.support ? l.placed[next].hcells : l.placed[next].cells, it.support ? poses[k]->mh : poses[k]->mt);
        ++next;
    }
}

Layout from_copies(const Scene &sc, const Placer &pl, const Copies &copies)
{
    Layout l;
    l.placed.resize(sc.items().size());
    for (size_t k = 0; k < copies.size(); ++k)
        pl.commit(l, int(k), 0, *copies[k].first, copies[k].second, false);
    return l;
}

size_t placed_count(const Layout &l)
{
    auto it = l.plates.find(0);
    return it == l.plates.end() ? 0 : it->second.items.size();
}

// fill_bed_upper_bound() on the bed as the copies get it.
size_t upper_bound(const ArrangePolygon &templ, const ArrangePolygons &fixed, const BedGeom &bed)
{
    const ExPolygons shape = item_shape(templ);
    if (shape.empty())
        return 0;
    ExPolygons occupied;
    for (const ArrangePolygon &f : fixed)
        if (f.bed_idx == 0 && (!f.is_bed_exclusion || bed_exclusion_applies(templ, f))) {
            ExPolygons s = item_shape(f);
            expolygons_rotate(s, f.rotation);
            translate(s, f.translation);
            append(occupied, std::move(s));
        }
    // The whole area of the bed, a circle's too, less what is taken inside it.
    double free_area = bed.area;
    for (const ExPolygon &e : intersection_ex(occupied, bed.inside()))
        free_area -= e.area();
    // Grown copies never share area, holes or not. The round joins of dilate() only cut inside the true
    // offset, so this area never exceeds the true one, and less a part per million for rounding.
    double copy_area = 0.;
    for (const ExPolygon &e : dilate(shape, std::max<coord_t>(0, templ.inflation)))
        copy_area += e.area();
    copy_area *= 1. - 1e-6;
    if (!(copy_area > 0.) || !std::isfinite(copy_area) || !(free_area > 0.) || !std::isfinite(free_area))
        return 0;
    const double n = std::floor(free_area / copy_area);
    return n >= double(std::numeric_limits<size_t>::max() / 2) ? std::numeric_limits<size_t>::max() / 2 : size_t(n);
}

} // namespace

size_t fill_bed_upper_bound(const ArrangePolygon &templ, const ArrangePolygons &fixed, const Points &bed)
{
    const std::optional<BedGeom> geom = bed_geom(classify_bed(bed), ArrangeParams(), false);
    return geom ? upper_bound(templ, fixed, *geom) : 0;
}

ArrangePolygons fill_bed(const ArrangePolygon &templ, const ArrangePolygons &fixed, const Points &bed_pts,
                         const ArrangeParams &params, size_t max_copies, const Control &control)
{
    Budget budget;
    budget.stop     = params.stopcondition;
    budget.deadline = control.deadline == std::chrono::steady_clock::time_point::max() ? job_deadline() : control.deadline;
    const bool                   deferred = defers_bed_shrink(bed_pts, params);
    const std::optional<BedGeom> bed      = bed_geom(classify_bed(bed_pts), params, deferred);
    if (!bed)
        return {};
    // Copies of one template share its materials, so the plate takes them all or none.
    {
        std::vector<const ArrangePolygon *> on{&templ, &templ};
        for (const ArrangePolygon &f : fixed)
            if (f.bed_idx == 0 && !f.is_virt_object && !f.is_bed_exclusion)
                on.push_back(&f);
        if (!materials_valid(on, params.allow_multi_materials_on_same_plate))
            return {};
    }
    const size_t limit = std::min(max_copies, upper_bound(templ, fixed, *bed));
    if (limit == 0)
        return {};
    ArrangePolygons copies(limit, templ);
    for (ArrangePolygon &c : copies) {
        c.bed_idx  = 0;
        c.priority = 0;
    }

    ArrangePolygons out;
    try {
        const Scene  sc(copies, fixed, *bed, params);
        const Placer pl(sc, budget);
        const Item  &it = sc.items().front();
        if (!it.valid)
            return {};
        const bool hull = it.support;
        Layout     empty;
        empty.placed.resize(limit);

        // 1. Greedy fill. Only the best completed layout is kept.
        Layout best = empty;
        greedy(sc, pl, best, 0, it.angles1);
        pl.check_cancel();

        // 2. Lattices of one copy, along either bed axis.
        std::vector<double> angles = it.angles1;
        for (double a : it.angles2)
            angles.push_back(a);
        std::vector<std::optional<Candidate>> found(angles.size() * 2);
        for_each_index(found.size(), params.parallel, [&](size_t k) {
            if (budget.expired())
                return;
            const Motif m = single(it.poses->get(angles[k / 2]), hull);
            if (auto basis = lattice_basis(m, int(k % 2), budget))
                found[k] = Candidate{basis->cell_area, m, *basis};
        });
        std::vector<Candidate> lattices;
        for (auto &f : found)
            if (f)
                lattices.push_back(*f);
        auto densest = [](std::vector<Candidate> &v) {
            std::stable_sort(v.begin(), v.end(), [](const Candidate &l, const Candidate &r) { return l.area_per_copy < r.area_per_copy; });
        };
        densest(lattices);

        // 3. Local polish of the best angle, then pairs turned by 180 degrees on the two best angles.
        if (!lattices.empty() && !it.angles2.empty() && !budget.expired()) {
            RotationPolicy policy = rotation_policy(templ, params);
            const std::vector<double> polish = angle_schedule(policy, item_shape(templ), 3, lattices.front().motif.parts.front().first->angle);
            std::vector<std::optional<Candidate>> more(polish.size() * 2);
            for_each_index(more.size(), params.parallel, [&](size_t k) {
                if (budget.expired())
                    return;
                const Motif m = single(it.poses->get(polish[k / 2]), hull);
                if (auto basis = lattice_basis(m, int(k % 2), budget))
                    more[k] = Candidate{basis->cell_area, m, *basis};
            });
            for (auto &f : more)
                if (f)
                    lattices.push_back(*f);
            densest(lattices);
        }
        std::vector<Candidate> pairs;
        {
            std::vector<double> best_angles;
            for (const Candidate &c : lattices)
                if (best_angles.size() < 2 &&
                    std::none_of(best_angles.begin(), best_angles.end(), [&](double a) { return std::abs(a - c.motif.parts.front().first->angle) < 1e-9; }))
                    best_angles.push_back(c.motif.parts.front().first->angle);
            // The item's own and its minimum bounding box angles too, where edges line up with the bed.
            for (size_t k = 0; k < std::min<size_t>(2, it.angles1.size()); ++k)
                if (std::none_of(best_angles.begin(), best_angles.end(), [&](double a) { return std::abs(a - it.angles1[k]) < 1e-9; }))
                    best_angles.push_back(it.angles1[k]);
            // A pair only where both its angles are allowed: a fixed or explicitly posed item never turns
            // by 180 degrees unless its poses say it may.
            const RotationPolicy policy  = rotation_policy(templ, params);
            const std::vector<double> allowed = angle_schedule(policy, item_shape(templ), 1);
            auto permitted = [&](double a) {
                return policy.mode == RotationMode::Automatic ||
                       std::any_of(allowed.begin(), allowed.end(), [&](double b) { return angle_key(a) == angle_key(b); });
            };
            std::vector<Motif> motifs;
            for (double a : best_angles)
                if (permitted(a) && permitted(a + PI))
                    for (Motif &m : dimers(it.poses->get(a), it.poses->get(a + PI), hull))
                        motifs.push_back(std::move(m));
            std::vector<std::optional<Candidate>> got(motifs.size() * 2);
            for_each_index(got.size(), params.parallel, [&](size_t k) {
                if (budget.expired())
                    return;
                if (auto basis = lattice_basis(motifs[k / 2], int(k % 2), budget))
                    got[k] = Candidate{basis->cell_area, motifs[k / 2], *basis};
            });
            for (auto &g : got)
                if (g)
                    pairs.push_back(*g);
            densest(pairs);
        }

        // 4. Place the densest lattices at their best phase and fill what they leave.
        std::vector<const Candidate *> chosen;
        for (size_t k = 0; k < std::min<size_t>(3, lattices.size()); ++k)
            chosen.push_back(&lattices[k]);
        for (size_t k = 0; k < std::min<size_t>(3, pairs.size()); ++k)
            chosen.push_back(&pairs[k]);
        // The convex hull fill's grid of bounding boxes, so this never does worse than it.
        std::vector<Candidate> grids;
        for (size_t a = 0; a < std::min<size_t>(2, it.angles1.size()); ++a) {
            const Pose &pose = it.poses->get(it.angles1[a]);
            if (pose.mt.empty())
                continue;
            Candidate          g;
            const BoundingBox &pbb = bb_of(pose, hull);
            g.motif         = single(pose, hull);
            g.basis.v1      = Vec2d(double(pbb.size().x() + SLIDE_BACKOFF), 0.);
            g.basis.v2      = Vec2d(0., double(pbb.size().y() + SLIDE_BACKOFF));
            g.area_per_copy = g.basis.v1.x() * g.basis.v2.y();
            grids.push_back(std::move(g));
        }
        for (const Candidate &g : grids)
            chosen.push_back(&g);
        // A slightly denser lattice at an odd angle may fit fewer copies on a finite bed than one lined
        // up with the bed edges: the densest at the item's own and its bounding box angles compete too.
        for (size_t a = 0; a < std::min<size_t>(2, it.angles1.size()); ++a)
            for (const std::vector<Candidate> *v : {&lattices, &pairs}) {
                const auto at = std::find_if(v->begin(), v->end(), [&](const Candidate &c) {
                    return std::abs(c.motif.parts.front().first->angle - it.angles1[a]) < 1e-9;
                });
                if (at != v->end() && std::find(chosen.begin(), chosen.end(), &*at) == chosen.end())
                    chosen.push_back(&*at);
            }
        std::vector<Copies> placed(chosen.size());
        for_each_index(chosen.size(), params.parallel, [&](size_t k) {
            if (!budget.expired())
                placed[k] = lattice_copies(sc, pl, empty, chosen[k]->motif, chosen[k]->basis, limit, 6);
        });
        pl.check_cancel();
        for (size_t k = 0; k < chosen.size(); ++k) {
            if (placed[k].empty() || (placed[k].size() <= placed_count(best) && budget.expired()))
                continue;
            Layout l = from_copies(sc, pl, placed[k]);
            greedy(sc, pl, l, placed[k].size(), it.angles1);
            if (placed_count(l) > placed_count(best))
                best = std::move(l);
        }
        pl.check_cancel();

        const Layout &l = best;
        if (auto p0 = l.plates.find(0); p0 != l.plates.end()) {
            int id = 0;
            for (int i : p0->second.items) {
                ArrangePolygon ap = templ;
                ap.translation    = l.placed[size_t(i)].t;
                ap.rotation       = l.placed[size_t(i)].pose->angle;
                ap.bed_idx        = 0;
                ap.itemid         = id++;
                out.push_back(std::move(ap));
            }
        }
    } catch (const Canceled &) {
        return {};
    }
    const std::vector<std::string> violations = verify(out, fixed, bed_pts, params, deferred);
    if (!violations.empty())
        throw std::runtime_error("shape-aware fill bed produced an invalid layout: " + violations.front());
    if (params.progressind)
        params.progressind(unsigned(out.size()), "");
    return out;
}

}}} // namespace Slic3r::arrangement::shape_aware
