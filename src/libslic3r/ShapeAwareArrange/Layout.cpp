#include "Layout.hpp"

#include "Exact.hpp"
#include "Raster.hpp"
#include "Scene.hpp"

#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <set>
#include <tuple>
#include <utility>
#include <vector>


namespace Slic3r { namespace arrangement { namespace shape_aware { namespace detail {

namespace {

void merge_bb(BoundingBox &into, const BoundingBox &bb)
{
    if (!bb.defined)
        return;
    if (!into.defined)
        into = bb;
    else
        into.merge(bb);
}

BoundingBox moved(BoundingBox bb, const Point &t)
{
    bb.translate(t);
    return bb;
}

// The axis moves of a slide: down, then left, toward the lower left corner.
constexpr int SLIDE_AXES[2][2] = {{1, -1}, {0, -1}};

// How far `moving` may travel along the axis before it could reach `other`, from their boxes alone.
coord_t box_gap(const BoundingBox &moving, const BoundingBox &other, int axis, int sign)
{
    return sign < 0 ? moving.min[axis] - other.max[axis] : other.min[axis] - moving.max[axis];
}

// Whether pose a at ta overlaps pose b at tb, by Layer H when `hull`, else by Layer T.
bool poses_overlap(const Pose &a, const Point &ta, const Pose &b, const Point &tb, bool hull)
{
    const Point rel = ta - tb;
    if (hull) {
        if (!moved(a.hull_bb, rel).overlap(b.hull_bb))
            return false;
        Polygon h = a.hull;
        h.translate(rel);
        return overlaps(h, b.hull_shrunk, b.hull_bb);
    }
    if (!moved(a.bb, rel).overlap(b.bb))
        return false;
    ExPolygons d = a.dil;
    translate(d, rel);
    return overlaps(d, moved(a.bb, rel), b.shrunk, b.bb);
}

// Whether pose a at ta overlaps a fixed object.
bool overlaps_fixed(const Pose &a, const Point &ta, const FixedObject &o, bool hull)
{
    if (hull) {
        if (!moved(a.hull_bb, ta).overlap(o.hull_bb))
            return false;
        Polygon h = a.hull;
        h.translate(ta);
        return overlaps(h, o.hull_shrunk, o.hull_bb);
    }
    if (!moved(a.bb, ta).overlap(o.bb))
        return false;
    ExPolygons d = a.dil;
    translate(d, ta);
    return overlaps(d, moved(a.bb, ta), o.shrunk, o.bb);
}

} // namespace

bool Objective::operator<(const Objective &o) const
{
    return std::tie(unplaced, plates, fill, pile, anchor, height, extruders) <
           std::tie(o.unplaced, o.plates, o.fill, o.pile, o.anchor, o.height, o.extruders);
}

uint64_t Rng::next()
{
    // splitmix64
    uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
    z          = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z          = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

void Placer::Shortlist::offer(const Candidate &c)
{
    if (best.size() == SIZE && !(c.score < best.back().score))
        return;
    const auto at = std::upper_bound(best.begin(), best.end(), c, [](const Candidate &x, const Candidate &y) { return x.score < y.score; });
    best.insert(at, c);
    if (best.size() > SIZE)
        best.pop_back();
}

void Placer::check_cancel() const
{
    if (m_budget.canceled())
        throw Canceled();
}

PlateState &Placer::plate_state(Layout &l, int plate) const
{
    auto it = l.plates.find(plate);
    if (it == l.plates.end()) {
        PlateState         ps;
        const PlateStatic &st = m_sc.plate(plate);
        ps.tboard             = st.tboard;
        ps.cboard             = st.cboard;
        ps.sboard             = st.sboard;
        it                    = l.plates.emplace(plate, std::move(ps)).first;
    }
    return it->second;
}

bool Placer::plate_is_empty(const Layout &l, int plate) const
{
    auto it = l.plates.find(plate);
    return (it == l.plates.end() || it->second.items.empty()) && m_sc.plate(plate).objects.empty();
}

bool Placer::plate_valid(const Layout &l, int plate) const
{
    std::vector<const ArrangePolygon *> on;
    for (const FixedObject &o : m_sc.plate(plate).objects)
        on.push_back(o.src);
    if (auto it = l.plates.find(plate); it != l.plates.end())
        for (int j : it->second.items)
            on.push_back(m_sc.items()[size_t(j)].ap);
    return materials_valid(on, m_sc.params().allow_multi_materials_on_same_plate);
}

bool Placer::admissible(const Layout &l, int item, int plate) const
{
    std::vector<const ArrangePolygon *> on{m_sc.items()[size_t(item)].ap};
    for (const FixedObject &o : m_sc.plate(plate).objects)
        on.push_back(o.src);
    if (auto it = l.plates.find(plate); it != l.plates.end())
        for (int j : it->second.items)
            on.push_back(m_sc.items()[size_t(j)].ap);
    return materials_valid(on, m_sc.params().allow_multi_materials_on_same_plate);
}

double Placer::candidate_score(const PlateState &ps, const BoundingBox &bb) const
{
    const BoundingBox &bed = m_sc.bed().bb;
    const double       w = std::max<double>(1., double(bed.size().x())), h = std::max<double>(1., double(bed.size().y()));
    BoundingBox        u = bb;
    merge_bb(u, ps.pile);
    const double area    = double(u.size().x()) * double(u.size().y()) / (w * h);
    const double gravity = double(bb.max.y() - bed.min.y()) / h + 0.5 * double(bb.max.x() - bed.min.x()) / w;
    return area + 0.1 * gravity;
}

std::vector<Layer> Placer::layers(const Item &it, const Pose &pose, const PlateState &ps, const Board &hb) const
{
    if (it.support)
        return {{&pose.mh, &ps.cboard}, {&pose.mh, &hb}};
    std::vector<Layer> out{{&pose.mt, &ps.tboard}, {&pose.mh, &hb}};
    if (m_sc.any_support())
        out.push_back({&pose.mh, &ps.sboard});
    return out;
}

void Placer::scan_row(const Bitmap &f, int j, const Pose &pose, const PlateState &ps, Shortlist &list) const
{
    const Grid &g = m_sc.grid();
    for (int i = f.next_free(j, 0); i >= 0; i = f.next_free(j, f.next_blocked(j, i))) {
        // Lower left stable: blocked below, and blocked or at the edge to the left by construction.
        if (j > 0 && !f.test(i, j - 1))
            continue;
        const Point  t = g.node(i + f.ox, j + f.oy);
        const double s = candidate_score(ps, moved(pose.bb, t));
        list.offer({true, s, &pose, t});
    }
}

void Placer::scan(const Bitmap &f, const Pose &pose, const PlateState &ps, Shortlist &list) const
{
    for (int j = 0; j < f.height(); ++j)
        scan_row(f, j, pose, ps, list);
}

double Placer::row_bound(const PlateState &ps, const Pose &pose, int py) const
{
    const BoundingBox &bed = m_sc.bed().bb;
    const double       w = std::max<double>(1., double(bed.size().x())), h = std::max<double>(1., double(bed.size().y()));
    const coord_t      ty = m_sc.grid().node(0, py).y();
    const coord_t      lo = ty + pose.bb.min.y(), hi = ty + pose.bb.max.y();
    double             uw = double(pose.bb.size().x()), uh = double(hi - lo);
    if (ps.pile.defined) {
        uw = std::max(uw, double(ps.pile.size().x()));
        uh = double(std::max(hi, ps.pile.max.y()) - std::min(lo, ps.pile.min.y()));
    }
    return uw * uh / (w * h) + 0.1 * double(hi - bed.min.y()) / h;
}

Placer::Candidate Placer::refine(Layout &l, int item, int plate, const Shortlist &list, bool drop_cal) const
{
    Candidate   best;
    PlateState &ps = plate_state(l, plate);
    for (const Candidate &c : list.best) {
        const Point slid = slide(l, item, plate, *c.pose, c.t, drop_cal);
        Point       use;
        if (certify(l, item, plate, *c.pose, slid, drop_cal))
            use = slid;
        else if (certify(l, item, plate, *c.pose, c.t, drop_cal))
            use = c.t;
        else
            continue; // never expected: the raster only over-covers
        const double s = candidate_score(ps, moved(c.pose->bb, use));
        if (!best.found || s < best.score)
            best = {true, s, c.pose, use};
    }
    return best;
}

Placer::Candidate Placer::raster_search(Layout &l, int item, int plate, const std::vector<double> &angles, bool drop_cal) const
{
    const Item  &it = m_sc.items()[size_t(item)];
    const Grid  &g  = m_sc.grid();
    Shortlist    list;
    PlateState  &ps = plate_state(l, plate);
    const Board &hb = m_sc.hboard(plate, it, drop_cal);
    for (double angle : angles) {
        check_cancel();
        const Pose &pose = it.poses->get(angle);
        if (pose.mt.empty())
            continue;
        // Rows that cannot beat the shortlist are not worth testing.
        RowVisitor visit;
        visit.want = [&](int py) { return list.best.size() < Shortlist::SIZE || row_bound(ps, pose, py) < list.best.back().score; };
        visit.done = [&](const Bitmap &f, int j) { scan_row(f, j, pose, ps, list); };
        forbidden_anchors(layers(it, pose, ps, hb), g.w, g.h, visit);
    }
    return refine(l, item, plate, list, drop_cal);
}

Placer::Candidate Placer::exact_search(Layout &l, int item, int plate, const std::vector<double> &angles, bool drop_cal) const
{
    const Item        &it  = m_sc.items()[size_t(item)];
    const PlateStatic &st  = m_sc.plate(plate);
    PlateState        &ps  = plate_state(l, plate);
    const BoundingBox &bed = m_sc.bed().bb;

    std::vector<Point> starts{bed.min};
    auto corners = [&](const BoundingBox &b) {
        starts.emplace_back(b.max.x(), b.min.y());
        starts.emplace_back(b.min.x(), b.max.y());
        starts.emplace_back(b.max.x(), bed.min.y());
        starts.emplace_back(bed.min.x(), b.max.y());
        starts.emplace_back(b.max.x(), b.max.y());
    };
    // Past a cut corner or a notch of the bed, along its edges. A bed of many vertices is a curve,
    // which leaves an item no such tight fit.
    if (const Polygons outline = to_polygons(m_sc.bed().region); count_points(outline) <= 32)
        for (const Polygon &ring : outline)
            for (const Point &p : ring.points) {
                starts.emplace_back(bed.min.x(), p.y());
                starts.emplace_back(p.x(), bed.min.y());
            }
    for (const FixedObject &o : st.objects)
        corners(o.bb);
    for (const Obstacle &o : st.obstacles)
        if (m_sc.applies(o, it, drop_cal))
            corners(o.bb);
    for (int j : ps.items)
        corners(l.placed[size_t(j)].world_bb);
    std::sort(starts.begin(), starts.end(), [](const Point &a, const Point &b) {
        return std::make_tuple(a.x() + a.y(), a.y(), a.x()) < std::make_tuple(b.x() + b.y(), b.y(), b.x());
    });
    starts.erase(std::unique(starts.begin(), starts.end()), starts.end());
    if (starts.size() > 160)
        starts.resize(160);

    Candidate    best;
    const size_t n_angles = std::min<size_t>(angles.size(), 4);
    auto         consider = [&](const Pose &pose, const Point &t) {
        if (!certify(l, item, plate, pose, t, drop_cal))
            return;
        const Point  slid = slide(l, item, plate, pose, t, drop_cal);
        const Point  use  = certify(l, item, plate, pose, slid, drop_cal) ? slid : t;
        const double sc   = candidate_score(ps, moved(pose.bb, use));
        if (!best.found || sc < best.score)
            best = {true, sc, &pose, use};
    };
    for (size_t a = 0; a < n_angles; ++a) {
        const Pose &pose = it.poses->get(angles[a]);
        if (pose.mt.empty())
            continue;
        // The other bed corners, where a part interlocks with one in the lower left corner.
        const Point b(SLIDE_BACKOFF, SLIDE_BACKOFF);
        consider(pose, Point(bed.max.x() - pose.bb.max.x(), bed.min.y() - pose.bb.min.y()) + Point(-b.x(), b.y()));
        consider(pose, Point(bed.min.x() - pose.bb.min.x(), bed.max.y() - pose.bb.max.y()) + Point(b.x(), -b.y()));
        consider(pose, bed.max - pose.bb.max - b);
        for (const Point &s : starts) {
            check_cancel();
            if (m_budget.expired())
                return best;
            consider(pose, s - pose.bb.min + b);
        }
    }
    return best;
}

bool Placer::place(Layout &l, int item, int plate, bool wide, bool exact, bool drop_cal) const
{
    const Item &it = m_sc.items()[size_t(item)];
    if (!it.valid || !admissible(l, item, plate))
        return false;
    // Grown shapes never share area and stay on the bed, so a plate with less room left than the
    // item takes cannot hold it, whatever the search would try.
    if (!it.angles1.empty() && plate_state(l, plate).used + it.poses->get(it.angles1.front()).area * (1. - 1e-3) > m_sc.bed().area)
        return false;
    const auto key = std::make_tuple(static_cast<const void *>(it.poses.get()), static_cast<const void *>(&m_sc.hboard(plate, it, drop_cal)), plate,
                                     int(wide) | int(exact) << 1 | int(drop_cal) << 2 | int(it.angles1.size()) << 3,
                                     it.angles1.empty() ? int64_t(0) : angle_key(it.angles1.front()));
    const uint64_t version = plate_state(l, plate).version;
    if (auto f = l.failed.find(key); f != l.failed.end() && f->second == version)
        return false;
    Candidate c = raster_search(l, item, plate, it.angles1, drop_cal);
    if (!c.found && wide && !it.angles2.empty())
        c = raster_search(l, item, plate, it.angles2, drop_cal);
    if (!c.found && exact && !m_budget.expired())
        c = exact_search(l, item, plate, it.angles1, drop_cal);
    if (!c.found) {
        l.failed[key] = version;
        return false;
    }
    commit(l, item, plate, *c.pose, c.t, drop_cal);
    return true;
}

bool Placer::place_anywhere(Layout &l, int item, bool exact) const
{
    if (!m_sc.items()[size_t(item)].valid)
        return false;
    for (int pass = 0; pass < (m_sc.any_calibration() ? 2 : 1); ++pass) {
        const bool drop_cal = pass == 1;
        // An empty plate that did not take the item stands for every empty plate with the same
        // obstacles; one with other obstacles, such as another plate's IMEX keep-outs, may still.
        std::vector<uint64_t> failed_empty;
        // Plates holding something that the quick search found no room on, for the wide angles and
        // the exact search before the item opens an empty plate.
        std::vector<int> busy;
        for (int p = 0; p < m_sc.plate_limit(); ++p) {
            const bool empty = plate_is_empty(l, p);
            if (!empty) {
                if (place(l, item, p, false, false, drop_cal))
                    return true;
                busy.push_back(p);
                continue;
            }
            const uint64_t sig = m_sc.plate(p).signature;
            if (std::find(failed_empty.begin(), failed_empty.end(), sig) != failed_empty.end()) {
                if (p > m_sc.last_fixed_plate())
                    break;
                continue;
            }
            for (int b : busy)
                if (place(l, item, b, true, exact, drop_cal))
                    return true;
            busy.clear();
            if (place(l, item, p, true, exact, drop_cal))
                return true;
            // Every plate past the last one with fixed items has the same obstacles.
            if (p > m_sc.last_fixed_plate())
                break;
            failed_empty.push_back(sig);
        }
        for (int b : busy)
            if (place(l, item, b, true, exact, drop_cal))
                return true;
    }
    return false;
}

void Placer::commit(Layout &l, int item, int plate, const Pose &pose, const Point &t, bool drop_cal) const
{
    Placed &p  = l.placed[size_t(item)];
    p.plate    = plate;
    p.pose     = &pose;
    p.drop_cal = drop_cal;
    repose(l, item, t);
    PlateState &ps = plate_state(l, plate);
    ps.tboard.add(p.cells);
    if (m_sc.any_support()) {
        ps.cboard.add(p.hcells);
        if (m_sc.items()[size_t(item)].support)
            ps.sboard.add(p.hcells);
    }
    ps.items.push_back(item);
    ps.used += pose.area;
    ++ps.version;
    merge_bb(ps.pile, p.world_bb);
}

void Placer::repose(Layout &l, int item, const Point &t) const
{
    Placed &p       = l.placed[size_t(item)];
    p.t             = t;
    p.world_rings   = std::make_shared<const Rings>(translated(p.pose->rings, t));
    p.world_bb      = moved(p.pose->bb, t);
    p.world_hull_bb = moved(p.pose->hull_bb, t);
    p.cells         = m_sc.cells(p.pose->dil, t);
    if (m_sc.any_support())
        p.hcells = m_sc.cells(p.pose->hull, t);
}

void Placer::rebuild_plate(Layout &l, int plate) const
{
    PlateState        &ps = plate_state(l, plate);
    const PlateStatic &st = m_sc.plate(plate);
    ps.tboard             = st.tboard;
    ps.cboard             = st.cboard;
    ps.sboard             = st.sboard;
    ps.pile               = BoundingBox();
    ps.used               = 0.;
    ++ps.version;
    for (int j : ps.items) {
        const Placed &p = l.placed[size_t(j)];
        ps.used += p.pose->area;
        ps.tboard.add(p.cells);
        if (m_sc.any_support()) {
            ps.cboard.add(p.hcells);
            if (m_sc.items()[size_t(j)].support)
                ps.sboard.add(p.hcells);
        }
        merge_bb(ps.pile, p.world_bb);
    }
}

void Placer::remove_many(Layout &l, const std::vector<int> &items) const
{
    std::set<int> touched;
    for (int item : items) {
        Placed &p = l.placed[size_t(item)];
        if (p.plate < 0)
            continue;
        PlateState &ps = plate_state(l, p.plate);
        ps.items.erase(std::remove(ps.items.begin(), ps.items.end(), item), ps.items.end());
        touched.insert(p.plate);
        p = Placed();
    }
    for (int plate : touched)
        rebuild_plate(l, plate);
}

Point Placer::slide(const Layout &l, int item, int plate, const Pose &pose, Point t, bool drop_cal) const
{
    const Item        &it  = m_sc.items()[size_t(item)];
    const PlateStatic &st  = m_sc.plate(plate);
    const auto         pit = l.plates.find(plate);
    const coord_t      clr = m_sc.tower_clearance();
    for (int round = 0; round < 4; ++round) {
        bool moved_any = false;
        for (const auto &dir : SLIDE_AXES) {
            const int axis = dir[0], sign = dir[1];
            Polygon   hull = pose.hull;
            hull.translate(t);
            const Rings       mr = translated(pose.rings, t), hr = translated(pose.hull_rings, t);
            const BoundingBox mb = moved(pose.bb, t), hb = moved(pose.hull_bb, t);
            coord_t           d  = m_sc.bed().slide(hull, hr, axis, sign);
            for (const Obstacle &o : st.obstacles)
                if (d > 0 && box_gap(hb, o.bb, axis, sign) < d && m_sc.applies(o, it, drop_cal))
                    d = std::min(d, slide_distance(hr, o.rings, axis, sign));
            for (const FixedObject &o : st.objects) {
                if (d <= 0)
                    break;
                if (it.support || o.support) {
                    if (box_gap(hb, o.hull_bb, axis, sign) < d)
                        d = std::min(d, slide_distance(hr, o.hull_rings, axis, sign));
                } else if (box_gap(mb, o.bb, axis, sign) < d)
                    d = std::min(d, slide_distance(mr, o.rings, axis, sign));
            }
            if (pit != l.plates.end())
                for (int j : pit->second.items) {
                    if (j == item)
                        continue;
                    if (d <= 0)
                        break;
                    const Placed &pj = l.placed[size_t(j)];
                    if (it.support || m_sc.items()[size_t(j)].support) {
                        if (box_gap(hb, pj.world_hull_bb, axis, sign) < d)
                            d = std::min(d, slide_distance(hr, translated(pj.pose->hull_rings, pj.t), axis, sign));
                    } else if (box_gap(mb, pj.world_bb, axis, sign) < d)
                        d = std::min(d, slide_distance(mr, *pj.world_rings, axis, sign));
                }
            if (it.tall && axis == 1 && sign < 0)
                for (const auto &[y1, y2] : st.towers) {
                    const coord_t low = pose.raw_bb.min.y() + t.y();
                    if (low >= y2 + clr)
                        d = std::min(d, low - (y2 + clr));
                }
            d -= SLIDE_BACKOFF;
            if (d > 0) {
                t[axis] += sign * d;
                moved_any = true;
            }
        }
        if (!moved_any)
            break;
    }
    return t;
}

bool Placer::certify(const Layout &l, int item, int plate, const Pose &pose, const Point &t, bool drop_cal, bool with_placed) const
{
    const Item &it   = m_sc.items()[size_t(item)];
    Polygon     hull = pose.hull;
    hull.translate(t);
    if (!m_sc.bed().contains(hull))
        return false;
    const PlateStatic &st = m_sc.plate(plate);
    for (const Obstacle &o : st.obstacles)
        if (m_sc.applies(o, it, drop_cal) && overlaps(hull, o.shrunk, o.bb))
            return false;
    if (it.tall) {
        const coord_t clr = m_sc.tower_clearance();
        const coord_t lo = pose.raw_bb.min.y() + t.y(), hi = pose.raw_bb.max.y() + t.y();
        for (const auto &[y1, y2] : st.towers)
            if (!(hi <= y1 - clr || lo >= y2 + clr))
                return false;
    }
    for (const FixedObject &o : st.objects)
        if (overlaps_fixed(pose, t, o, it.support || o.support))
            return false;
    if (with_placed)
        if (auto pit = l.plates.find(plate); pit != l.plates.end())
            for (int j : pit->second.items)
                if (j != item && poses_overlap(pose, t, *l.placed[size_t(j)].pose, l.placed[size_t(j)].t, it.support || m_sc.items()[size_t(j)].support))
                    return false;
    return true;
}

Objective Placer::score(const Layout &l) const
{
    Objective                    o;
    int                          last = -1;
    std::map<int, double>        area;
    std::map<int, std::set<int>> filaments;
    std::map<int, std::pair<double, double>> heights;
    for (size_t i = 0; i < m_sc.items().size(); ++i) {
        const Placed &p = l.placed[i];
        if (p.plate < 0) {
            ++o.unplaced;
            continue;
        }
        const Item &it = m_sc.items()[i];
        last = std::max(last, p.plate);
        area[p.plate] += it.area;
        filaments[p.plate].insert(it.extruders.begin(), it.extruders.end());
        auto h = heights.emplace(p.plate, std::make_pair(it.ap->height, it.ap->height)).first;
        h->second.first  = std::min(h->second.first, it.ap->height);
        h->second.second = std::max(h->second.second, it.ap->height);
    }
    o.plates = last + 1;
    for (int p = 0; p <= last; ++p)
        o.fill.push_back(-int64_t(std::llround(area[p])));
    const ArrangeParams &prm    = m_sc.params();
    const BoundingBox   &bed    = m_sc.bed().bb;
    const Vec2d          anchor = bed.min.cast<double>() + Vec2d(double(bed.size().x()) * prm.align_center.x(), double(bed.size().y()) * prm.align_center.y());
    for (const auto &[p, ps] : l.plates)
        if (ps.pile.defined) {
            o.pile += int64_t(std::llround(unscaled(ps.pile.size().x()) * unscaled(ps.pile.size().y())));
            o.anchor += int64_t(std::llround(unscaled((ps.pile.center().cast<double>() - anchor).norm())));
        }
    for (const auto &[p, h] : heights)
        o.height += int64_t(std::llround((h.second - h.first) * 10.));
    for (const auto &[p, f] : filaments)
        o.extruders += int64_t(f.size());
    return o;
}

void Placer::compact(Layout &l) const
{
    for (int round = 0; round < 2; ++round) {
        bool any = false;
        for (auto &[plate, ps] : l.plates) {
            bool changed = false;
            for (int item : std::vector<int>(ps.items)) {
                check_cancel();
                if (m_budget.expired())
                    break;
                const Placed p    = l.placed[size_t(item)];
                const Point  slid = slide(l, item, plate, *p.pose, p.t, p.drop_cal);
                if (slid != p.t && certify(l, item, plate, *p.pose, slid, p.drop_cal)) {
                    repose(l, item, slid);
                    changed = true;
                }
            }
            if (changed)
                rebuild_plate(l, plate);
            any |= changed;
        }
        if (!any || m_budget.expired())
            break;
        // Room freed by sliding may take an item left out.
        for (size_t i = 0; i < m_sc.items().size() && !m_budget.expired(); ++i)
            if (l.placed[i].plate < 0 && m_sc.items()[i].valid)
                place_anywhere(l, int(i), true);
    }
}

void Placer::align(Layout &l) const
{
    const ArrangeParams &prm = m_sc.params();
    // Aligning would carry objects taller than the rod clearance back into a compacted tower's Y span.
    const bool tall_tower = prm.compacted_tower_growth >= 0 &&
                            std::any_of(m_sc.items().begin(), m_sc.items().end(), [](const Item &it) { return it.tall; });
    const bool custom = std::abs(prm.align_center.x() - 0.5) > 0.001 || std::abs(prm.align_center.y() - 0.5) > 0.001;
    if (tall_tower || (!prm.do_final_align && !custom))
        return;
    const BoundingBox &bed    = m_sc.bed().bb;
    const Vec2d        target = bed.min.cast<double>() + Vec2d(double(bed.size().x()) * prm.align_center.x(),
                                                                double(bed.size().y()) * prm.align_center.y());
    for (auto &entry : l.plates) {
        const int   plate = entry.first;
        PlateState &ps    = entry.second;
        if (ps.items.empty() || !ps.pile.defined)
            continue;
        const Vec2d shift = target - ps.pile.center().cast<double>();
        const Point full(coord_t(std::llround(shift.x())), coord_t(std::llround(shift.y())));
        const std::vector<Point> tries{full,
                                       Point(full.x() * 3 / 4, full.y() * 3 / 4),
                                       Point(full.x() / 2, full.y() / 2),
                                       Point(full.x() / 4, full.y() / 4),
                                       Point(full.x(), 0),
                                       Point(0, full.y())};
        for (const Point &s : tries) {
            check_cancel();
            if (s == Point(0, 0) || m_budget.expired())
                continue;
            // The pile moves as one, so only what stays put can block it.
            const bool ok = std::all_of(ps.items.begin(), ps.items.end(), [&](int item) {
                const Placed &p = l.placed[size_t(item)];
                return certify(l, item, plate, *p.pose, p.t + s, p.drop_cal, false);
            });
            if (ok) {
                for (int item : ps.items)
                    repose(l, item, l.placed[size_t(item)].t + s);
                rebuild_plate(l, plate);
                break;
            }
        }
    }
}

}}}} // namespace Slic3r::arrangement::shape_aware::detail
