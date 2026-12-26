// The shape-aware arranger for mixed items: a deterministic portfolio of constructive orders, ruin
// and recreate on the best, slide compaction and a rigid final alignment.

#include "Engine.hpp"

#include "Exact.hpp"
#include "Layout.hpp"
#include "Raster.hpp"
#include "Scene.hpp"

#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Geometry/Circle.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/ShapeAwareArrange.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <ratio>
#include <set>
#include <stdexcept>
#include <tbb/parallel_for.h>
#include <utility>
#include <vector>

namespace Slic3r { namespace arrangement { namespace shape_aware {

using namespace detail;

RotationPolicy rotation_policy(const ArrangePolygon &item, const ArrangeParams &params)
{
    RotationPolicy p;
    p.original_yaw = item.rotation;
    if (!params.allow_rotations)
        p.mode = RotationMode::Fixed;
    else if (item.footprint && !item.footprint->rigid && !item.footprint->posed.empty()) {
        p.mode = RotationMode::ExplicitDeltas;
        for (const auto &posed : item.footprint->posed)
            p.allowed_deltas.push_back(posed.first - item.rotation);
    } else
        p.mode = RotationMode::Automatic;
    return p;
}

std::vector<double> angle_schedule(const RotationPolicy &policy, const ExPolygons &shape, int tier, double around)
{
    std::vector<double> out;
    auto add = [&out](double a) {
        const double n = std::fmod(std::fmod(a, 2. * PI) + 2. * PI, 2. * PI);
        if (std::none_of(out.begin(), out.end(), [n](double b) {
                const double d = std::abs(b - n);
                return std::min(d, 2. * PI - d) < 1e-9;
            }))
            out.push_back(n);
    };
    switch (policy.mode) {
    case RotationMode::Inherit:
    case RotationMode::Fixed: add(policy.original_yaw); break;
    case RotationMode::ExplicitDeltas:
        for (double d : policy.allowed_deltas)
            add(policy.original_yaw + d);
        break;
    case RotationMode::Automatic: {
        const Polygon hull = hull_of(shape);
        if (tier == 1) {
            add(policy.original_yaw);
            const double base = min_area_bbox_angle(hull);
            for (double deg : {0., 90., 180., 270., 45., 135., 225., 315.})
                add(base + deg * PI / 180.);
        } else if (tier == 2) {
            for (int k = 0; k < 24; ++k)
                add(policy.original_yaw + k * PI / 12.);
            for (double a : hull_edge_angles(hull, 12)) {
                add(a);
                add(a + PI / 2.);
            }
        } else
            for (double deg : {-5., 5., -2., 2., -1., 1.})
                add(around + deg * PI / 180.);
        break;
    }
    }
    return out;
}

bool enabled(const ArrangeParams &params) { return params.shape_aware && !params.is_seq_print && !params.is_belt; }

BedShape classify_bed(const Points &bed)
{
    BedShape out;
    if (bed.size() < 3)
        return out;
    Polygon poly(bed);
    if (!std::all_of(bed.begin(), bed.end(), [](const Point &p) { return measurable(p); })) {
        // Left to bed_geom(), which refuses it.
        out.kind = BedShape::Poly;
        out.poly = std::move(poly);
        return out;
    }
    if (poly.area() < 0.)
        poly.reverse();
    const BoundingBox bb(bed);
    const double      area = poly.area();
    // BuildVolume's rules, on the scaled points as the arranger has them.
    if (bed.size() >= 4 && std::abs(area - double(bb.size().x()) * double(bb.size().y())) < sqr(double(SCALED_EPSILON))) {
        out.kind = BedShape::Box;
        out.box  = bb;
        return out;
    }
    if (bed.size() > 3) {
        Vec2ds mm;
        for (const Point &p : poly.points)
            mm.push_back(unscaled(p));
        const Geometry::Circled c = Geometry::circle_ransac(mm);
        // Points almost on a line give a circle too large for any coordinate.
        bool circle = c.radius > 0. && measurable(scaled<double>(c.radius)) && measurable(scaled<double>(c.center.x())) &&
                      measurable(scaled<double>(c.center.y()));
        Vec2d prev = mm.back();
        for (size_t k = 0; circle && k < mm.size(); prev = mm[k], ++k)
            // Every vertex on the circle, and no edge cutting into it by more than 3 mm: a 4-vertex
            // diamond is never a circle.
            circle = std::abs((mm[k] - c.center).norm() - c.radius) <= 0.005 && c.radius - (0.5 * (prev + mm[k]) - c.center).norm() <= 3.;
        if (circle) {
            out.kind   = BedShape::Circle;
            out.center = Point(scaled(c.center.x()), scaled(c.center.y()));
            out.radius = scaled<double>(c.radius);
            return out;
        }
    }
    out.kind = BedShape::Poly;
    out.poly = std::move(poly);
    return out;
}

bool has_room(const BedShape &bed, const ArrangeParams &params, bool shrink_deferred)
{
    return bed_geom(bed, params, shrink_deferred).has_value();
}

bool defers_bed_shrink(const Points &bed, const ArrangeParams &params)
{
    if (!enabled(params))
        return false;
    const BedShape::Kind k = classify_bed(bed).kind;
    return k == BedShape::Circle || k == BedShape::Poly;
}

namespace detail {

void for_each_index(size_t n, bool parallel, const std::function<void(size_t)> &fn)
{
    if (parallel && n > 1)
        tbb::parallel_for(size_t(0), n, [&fn](size_t k) { fn(k); });
    else
        for (size_t k = 0; k < n; ++k)
            fn(k);
}

namespace {

double ms_since(std::chrono::steady_clock::time_point t0)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
}

// Six deterministic starting orders within priority groups.
std::vector<std::vector<int>> make_orders(const Scene &sc, const Placer &pl, const std::vector<int> &valid)
{
    const std::vector<Item> &items = sc.items();
    const size_t             n     = items.size();
    std::vector<double>      area(n, 0.), longest(n, 0.), waste(n, 0.), feasible(n, 0.), jitter(n, 0.), height(n, 0.);
    Rng                      rng(0x5eed);
    // How many free spots an item has on an empty first plate: the fewer, the earlier it goes. The
    // same for every item of a class tested against the same obstacles.
    std::map<std::pair<const Pose *, const Board *>, double> free_spots;
    for (int i : valid) {
        pl.check_cancel();
        const Item &it   = items[size_t(i)];
        const Pose &pose = it.poses->get(it.angles1.front());
        area[size_t(i)]    = it.area;
        longest[size_t(i)] = double(std::max(pose.raw_bb.size().x(), pose.raw_bb.size().y()));
        const double hull  = it.poses->base_hull().area();
        waste[size_t(i)]   = hull > 0. ? (hull - it.poses->base_area()) / hull : 0.;
        height[size_t(i)]  = it.ap->height;
        const uint64_t draw = rng.next() % 1000;
        jitter[size_t(i)]  = (waste[size_t(i)] + 0.25) * (0.5 + double(draw) / 1000.);
        const Board &hb  = sc.hboard(0, it, false);
        const auto   key = std::make_pair(&pose, &hb);
        auto         hit = free_spots.find(key);
        if (hit == free_spots.end()) {
            PlateState ps;
            const PlateStatic &st = sc.plate(0);
            ps.tboard = st.tboard;
            ps.cboard = st.cboard;
            ps.sboard = st.sboard;
            hit = free_spots.emplace(key, double(forbidden_anchors(pl.layers(it, pose, ps, hb), sc.grid().w, sc.grid().h).count_free())).first;
        }
        feasible[size_t(i)] = hit->second;
    }

    // Strict lexicographic orders: priority, bed temperature, the key, then the input index.
    auto prefix = [&](int a, int b) {
        const ArrangePolygon &x = *items[size_t(a)].ap, &y = *items[size_t(b)].ap;
        if (x.priority != y.priority)
            return x.priority > y.priority ? -1 : 1;
        if (x.first_bed_temp != y.first_bed_temp)
            return x.first_bed_temp > y.first_bed_temp ? -1 : 1;
        return 0;
    };
    auto by = [&](const std::vector<double> &key, bool descending) {
        return [&, descending](int a, int b) {
            if (int p = prefix(a, b))
                return p < 0;
            if (key[size_t(a)] != key[size_t(b)])
                return descending ? key[size_t(a)] > key[size_t(b)] : key[size_t(a)] < key[size_t(b)];
            return a < b;
        };
    };
    auto material = [&](int a, int b) {
        if (int p = prefix(a, b))
            return p < 0;
        const Item &x = items[size_t(a)], &y = items[size_t(b)];
        if (x.extruders != y.extruders)
            return x.extruders < y.extruders;
        if (height[size_t(a)] != height[size_t(b)])
            return height[size_t(a)] > height[size_t(b)];
        if (area[size_t(a)] != area[size_t(b)])
            return area[size_t(a)] > area[size_t(b)];
        return a < b;
    };

    std::vector<std::vector<int>> orders(6, valid);
    std::sort(orders[0].begin(), orders[0].end(), by(area, true));
    std::sort(orders[1].begin(), orders[1].end(), by(longest, true));
    std::sort(orders[2].begin(), orders[2].end(), by(waste, true));
    std::sort(orders[3].begin(), orders[3].end(), by(feasible, false));
    std::sort(orders[4].begin(), orders[4].end(), material);
    std::sort(orders[5].begin(), orders[5].end(), by(jitter, true));
    return orders;
}

// Ruin and recreate around the best layout, for a fixed number of moves. Accepts only strict
// improvements that keep every plate's materials valid; a move cut short by the deadline is dropped.
Layout improve(const Placer &pl, const Scene &sc, const Layout &start, uint64_t seed, int iters, int plate_bound)
{
    const Budget &budget = pl.budget();
    Rng           rng(seed);
    Layout        best = start;
    Objective     bs   = pl.score(best);
    const int     n    = int(sc.items().size());
    for (int it = 0; it < iters && !budget.expired(); ++it) {
        if (bs.unplaced == 0 && bs.plates <= plate_bound)
            break;
        Layout           cur = best;
        std::vector<int> removed;
        std::vector<int> used;
        for (const auto &[p, ps] : cur.plates)
            if (!ps.items.empty())
                used.push_back(p);
        auto take = [&](int i) {
            if (std::find(removed.begin(), removed.end(), i) == removed.end())
                removed.push_back(i);
        };
        // The k items nearest to a random one on a plate.
        auto ruin_near = [&](int plate, size_t k) {
            const std::vector<int> &on = cur.plates[plate].items;
            if (on.empty() || k == 0)
                return;
            const size_t     pick = rng.below(on.size());
            const Point      c    = cur.placed[size_t(on[pick])].world_bb.center();
            std::vector<int> sorted(on);
            std::stable_sort(sorted.begin(), sorted.end(), [&](int a, int b) {
                return (cur.placed[size_t(a)].world_bb.center() - c).cast<double>().squaredNorm() <
                       (cur.placed[size_t(b)].world_bb.center() - c).cast<double>().squaredNorm();
            });
            for (size_t j = 0; j < std::min(k, sorted.size()); ++j)
                take(sorted[j]);
        };
        switch (int((uint64_t(it) + seed) % 4)) {
        case 0: // empty the last plate into the earlier ones, making room there
            if (!used.empty()) {
                for (int i : cur.plates[used.back()].items)
                    take(i);
                if (used.size() > 1) {
                    const size_t plate = rng.below(used.size() - 1);
                    const size_t count = rng.below(7);
                    ruin_near(used[plate], count);
                }
            }
            break;
        case 1: // rebuild a cavity
            if (!used.empty()) {
                const size_t plate = rng.below(used.size());
                const size_t count = 3 + rng.below(6);
                ruin_near(used[plate], count);
            }
            break;
        case 2: // exchange pieces between adjacent plates
            if (used.size() >= 2) {
                const size_t a     = rng.below(used.size() - 1);
                const size_t pairs = 1 + rng.below(2);
                for (size_t k = 0; k < pairs; ++k)
                    for (int p : {used[a], used[a + 1]}) {
                        const std::vector<int> &on = cur.plates[p].items;
                        if (!on.empty()) {
                            const size_t pick = rng.below(on.size());
                            take(on[pick]);
                        }
                    }
            } else if (!used.empty()) {
                const size_t count = 2 + rng.below(3);
                ruin_near(used.front(), count);
            }
            break;
        default: // rebuild the top row of a pile
            if (!used.empty()) {
                const size_t       plate = rng.below(used.size());
                const PlateState  &ps    = cur.plates[used[plate]];
                std::vector<coord_t> heights;
                for (int i : ps.items)
                    heights.push_back(cur.placed[size_t(i)].world_bb.size().y());
                if (heights.empty() || !ps.pile.defined)
                    break;
                std::nth_element(heights.begin(), heights.begin() + heights.size() / 2, heights.end());
                const coord_t row = heights[heights.size() / 2];
                for (int i : ps.items)
                    if (removed.size() < 8 && cur.placed[size_t(i)].world_bb.max.y() >= ps.pile.max.y() - row)
                        take(i);
            }
            break;
        }
        for (int i = 0; i < n; ++i)
            if (cur.placed[size_t(i)].plate < 0 && sc.items()[size_t(i)].valid)
                take(i);
        if (removed.empty())
            continue;
        std::set<int> touched;
        for (int i : removed)
            if (cur.placed[size_t(i)].plate >= 0)
                touched.insert(cur.placed[size_t(i)].plate);
        pl.remove_many(cur, removed);
        std::stable_sort(removed.begin(), removed.end(), [&](int a, int b) { return sc.items()[size_t(a)].area > sc.items()[size_t(b)].area; });
        for (size_t k = 0; k + 1 < removed.size(); ++k) {
            const bool swap = rng.below(4) == 0;
            if (swap)
                std::swap(removed[k], removed[k + 1]);
        }
        bool cut = false;
        for (int i : removed) {
            if (budget.expired()) {
                cut = true;
                break;
            }
            // Raster only: the exact search is kept for what is left at the end.
            pl.place_anywhere(cur, i, false);
        }
        if (cut)
            break;
        // Removing items may break a plate's materials rule, which placing only ever checks for the newcomer.
        if (std::any_of(touched.begin(), touched.end(), [&](int p) { return !pl.plate_valid(cur, p); }))
            continue;
        const Objective s = pl.score(cur);
        if (s < bs) {
            best = std::move(cur);
            bs   = s;
        }
    }
    return best;
}

} // namespace

bool run(ArrangePolygons &items, const ArrangePolygons &fixed, BedGeom bed, const ArrangeParams &params, const Control &control)
{
    const auto t_start = std::chrono::steady_clock::now();
    Timings    times;
    Budget     budget;
    budget.stop     = params.stopcondition;
    budget.deadline = control.deadline == std::chrono::steady_clock::time_point::max() ? job_deadline() : control.deadline;
    try {
        auto         t0 = std::chrono::steady_clock::now();
        const Scene  sc(items, fixed, std::move(bed), params);
        const Placer pl(sc, budget);
        const size_t n = items.size();
        std::vector<int> valid;
        double           grown_area = 0.;
        for (size_t i = 0; i < n; ++i)
            if (sc.items()[i].valid) {
                valid.push_back(int(i));
                grown_area += sc.items()[i].poses->get(sc.items()[i].angles1.front()).area;
            }
        // No layout uses fewer plates than the grown areas need, nor more than the plate limit; bed_geom()
        // lets no bed without area through.
        const int plate_bound = int(std::max(1., std::min(double(sc.plate_limit()), std::ceil(grown_area / sc.bed().area - 1e-9))));
        const std::vector<std::vector<int>> orders = make_orders(sc, pl, valid);
        times.scene = ms_since(t0);

        t0 = std::chrono::steady_clock::now();
        std::vector<Layout>    layouts(orders.size());
        std::vector<Objective> scores(orders.size());
        std::vector<char>      cut(orders.size(), 0); // not every item was tried to the end
        for_each_index(orders.size(), params.parallel, [&](size_t k) {
            Layout l;
            l.placed.resize(n);
            for (int i : orders[k])
                if ((budget.expired() || !pl.place_anywhere(l, i, true)) && budget.expired()) {
                    cut[k] = 1;
                    break;
                }
            scores[k]  = pl.score(l);
            layouts[k] = std::move(l);
        });
        pl.check_cancel();
        size_t best = 0;
        for (size_t k = 1; k < orders.size(); ++k)
            if (cut[k] != cut[best] ? cut[k] < cut[best] : scores[k] < scores[best])
                best = k;
        Layout result     = std::move(layouts[best]);
        bool   incomplete = cut[best] != 0;
        times.construct = ms_since(t0);

        t0 = std::chrono::steady_clock::now();
        const bool at_bound = scores[best].unplaced == 0 && scores[best].plates <= plate_bound;
        if (!at_bound && !budget.expired()) {
            // A fixed amount of work, so the result does not depend on the machine.
            const int              iters = std::clamp(int(valid.size()), 8, 32);
            std::vector<Layout>    chains(4);
            std::vector<Objective> cs(4);
            for_each_index(chains.size(), params.parallel, [&](size_t c) {
                chains[c] = improve(pl, sc, result, c + 1, iters, plate_bound);
                cs[c]     = pl.score(chains[c]);
            });
            pl.check_cancel();
            size_t bc = 0;
            for (size_t c = 1; c < chains.size(); ++c)
                if (cs[c] < cs[bc])
                    bc = c;
            if (cs[bc] < pl.score(result))
                result = std::move(chains[bc]);
        }
        times.improve = ms_since(t0);

        t0 = std::chrono::steady_clock::now();
        pl.compact(result);
        // The exact search for what is still left out.
        bool all_tried = true;
        for (size_t i = 0; i < n && all_tried; ++i)
            if (result.placed[i].plate < 0 && sc.items()[i].valid)
                all_tried = !budget.expired() && (pl.place_anywhere(result, int(i), true) || !budget.expired());
        incomplete &= !all_tried;
        pl.check_cancel();
        times.compact = ms_since(t0);

        t0 = std::chrono::steady_clock::now();
        pl.align(result);
        pl.check_cancel();
        times.align = ms_since(t0);

        // Dense placement order: plate by plate, as placed.
        int id = 0;
        for (const auto &[plate, ps] : result.plates)
            for (int i : ps.items) {
                const Placed &p              = result.placed[size_t(i)];
                items[size_t(i)].translation = p.t;
                items[size_t(i)].rotation    = p.pose->angle;
                items[size_t(i)].bed_idx     = plate;
                items[size_t(i)].itemid      = id++;
            }
        for (size_t i = 0; i < n; ++i)
            if (result.placed[i].plate < 0) {
                items[i].bed_idx = UNARRANGED;
                items[i].itemid  = id++;
            }
        times.total = ms_since(t_start);
        if (control.timings)
            *control.timings = times;
        if (control.cut_incomplete)
            *control.cut_incomplete = incomplete;
        return true;
    } catch (const Canceled &) {
        return false;
    }
}

} // namespace detail

std::chrono::steady_clock::time_point job_deadline()
{
    using Clock = std::chrono::steady_clock;
    return Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(TIME_LIMIT_S - VERIFY_RESERVE_S));
}

bool arrange(ArrangePolygons &items, const ArrangePolygons &fixed, const BedShape &bed, const ArrangeParams &params, bool shrink_deferred,
             const Control &control)
{
    std::optional<BedGeom> geom = bed_geom(bed, params, shrink_deferred);
    if (!geom)
        throw std::runtime_error("shape-aware arrange: the bed is infinite or has no room left");
    return detail::run(items, fixed, std::move(*geom), params, control);
}

}}} // namespace Slic3r::arrangement::shape_aware
