#include "Scene.hpp"

#include "Exact.hpp"
#include "Raster.hpp"

#include "libnest2d/common.hpp"
#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Geometry/ConvexHull.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/ShapeAwareArrange.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <boost/container_hash/hash.hpp>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace Slic3r { namespace arrangement { namespace shape_aware { namespace detail {

namespace {

constexpr int64_t ANGLE_SCALE = 1000000000; // buckets per radian

double normalized(double angle)
{
    double a = std::fmod(angle, 2. * PI);
    return a < 0. ? a + 2. * PI : a;
}

Polygon rect(const BoundingBox &b) { return b.polygon(); }

// The Layer H hull of a shape grown by `inflation` and of the arrange polygon `poly` grown the same.
Polygon layer_h_hull(const ExPolygons &dil, const Polygon &poly, coord_t inflation)
{
    Polygons all = to_polygons(dil);
    if (poly.size() >= 3) {
        Polygons grown = inflation > 0 ? to_polygons(dilate(ExPolygons{ExPolygon(poly)}, inflation)) : Polygons{poly};
        append(all, std::move(grown));
    }
    return Geometry::convex_hull(all);
}

uint64_t hash_shape(uint64_t seed, const ExPolygons &shape)
{
    size_t s = size_t(seed);
    for (const Polygon &p : to_polygons(shape))
        for (const Point &pt : p.points) {
            boost::hash_combine(s, pt.x());
            boost::hash_combine(s, pt.y());
        }
    return uint64_t(s);
}

} // namespace

int64_t angle_key(double angle)
{
    const int64_t full = int64_t(std::llround(2. * PI * double(ANGLE_SCALE)));
    return int64_t(std::llround(normalized(angle) * double(ANGLE_SCALE))) % full;
}

ExPolygons item_shape(const ArrangePolygon &ap)
{
    ExPolygons shape;
    if (ap.footprint && !ap.footprint->shape.empty())
        shape = ap.footprint->shape;
    else if (ap.poly.contour.size() >= 3)
        shape = ExPolygons{ap.poly};
    // Normalizes orientation and drops degenerate parts.
    return shape.empty() ? shape : union_ex(shape);
}

std::vector<std::pair<double, ExPolygons>> item_posed(const ArrangePolygon &ap)
{
    if (ap.footprint && !ap.footprint->rigid)
        return ap.footprint->posed;
    return {};
}

PlacedGeometry placed_geometry(const ArrangePolygon &ap)
{
    PlacedGeometry g;
    const auto     posed = item_posed(ap);
    const auto     at    = std::find_if(posed.begin(), posed.end(), [&](const auto &p) { return angle_key(p.first) == angle_key(ap.rotation); });
    if (at != posed.end())
        g.shape = union_ex(at->second);
    else {
        g.shape = item_shape(ap);
        expolygons_rotate(g.shape, ap.rotation);
    }
    translate(g.shape, ap.translation);
    g.inflation = std::max<coord_t>(0, ap.inflation);
    g.dil       = dilate(g.shape, g.inflation);
    g.bb        = get_extents(g.dil);
    Polygon poly = ap.poly.contour;
    if (poly.size() >= 3) {
        poly.rotate(ap.rotation);
        poly.translate(ap.translation);
    } else
        poly.clear();
    g.hull   = layer_h_hull(g.dil, poly, g.inflation);
    g.raw_bb = get_extents(g.shape);
    if (!poly.empty())
        g.raw_bb.merge(get_extents(poly));
    return g;
}

PoseSet::PoseSet(ExPolygons base, Polygon hull_base, coord_t inflation, coord_t cell, std::vector<std::pair<double, ExPolygons>> posed)
    : m_base(std::move(base))
    , m_hull_base(std::move(hull_base))
    , m_inflation(std::max<coord_t>(0, inflation))
    , m_cell(cell)
    , m_posed(std::move(posed))
{
    m_base_hull = hull_of(m_base);
    for (const ExPolygon &e : m_base)
        m_area += e.area();
}

std::vector<double> PoseSet::posed_angles() const
{
    std::vector<double> out;
    for (const auto &p : m_posed)
        out.push_back(p.first);
    return out;
}

const Pose &PoseSet::get(double angle) const
{
    const int64_t key = angle_key(angle);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (auto it = m_cache.find(key); it != m_cache.end())
            return *it->second;
    }
    auto       pose = std::make_unique<Pose>();
    ExPolygons shape;
    double     canonical = double(key) / double(ANGLE_SCALE);
    if (m_posed.empty()) {
        shape = m_base;
        expolygons_rotate(shape, canonical);
    } else {
        auto it = std::find_if(m_posed.begin(), m_posed.end(), [&](const auto &p) { return angle_key(p.first) == key; });
        if (it == m_posed.end()) {
            // An item that may not turn, at an angle without a posed shape: turned rigidly, as
            // placed_geometry() has it.
            shape = m_base;
            expolygons_rotate(shape, canonical);
        } else {
            shape     = it->second;
            canonical = it->first;
        }
    }
    Polygon poly = m_hull_base;
    if (poly.size() >= 3)
        poly.rotate(canonical);
    else
        poly.clear();
    pose->angle       = canonical;
    pose->raw_bb      = get_extents(shape);
    if (!poly.empty())
        pose->raw_bb.merge(get_extents(poly));
    pose->dil         = dilate(shape, m_inflation);
    pose->shrunk      = certify_shrunk(pose->dil);
    pose->bb          = get_extents(pose->dil);
    pose->rings       = to_rings(pose->dil);
    pose->hull        = layer_h_hull(pose->dil, poly, m_inflation);
    pose->hull_shrunk = certify_shrunk(ExPolygons{ExPolygon(pose->hull)});
    pose->hull_bb     = get_extents(pose->hull);
    pose->hull_rings  = to_rings(pose->hull);
    pose->mt          = rasterize(pose->dil, m_cell, Point(0, 0));
    pose->mh          = rasterize(Polygons{pose->hull}, m_cell, Point(0, 0));
    for (const ExPolygon &e : pose->dil)
        pose->area += e.area();

    std::lock_guard<std::mutex> lock(m_mutex);
    auto                       &slot = m_cache[key];
    if (!slot)
        slot = std::move(pose);
    return *slot;
}

BedGeom BedGeom::make_box(const BoundingBox &b)
{
    BedGeom g;
    g.kind = Box;
    g.box  = b;
    g.bb   = b;
    g.area = double(b.size().x()) * double(b.size().y());
    return g;
}

BedGeom BedGeom::make_circle(const Point &c, double r)
{
    BedGeom g;
    g.kind   = Circle;
    g.center = c;
    g.radius = std::max(0., r);
    const coord_t ir = coord_t(std::ceil(g.radius));
    g.bb             = BoundingBox(c - Point(ir, ir), c + Point(ir, ir));
    g.area           = PI * g.radius * g.radius;
    return g;
}

BedGeom BedGeom::make_poly(const ExPolygons &region)
{
    BedGeom g;
    g.kind         = Poly;
    g.region       = region;
    g.region_rings = to_rings(region);
    g.bb           = get_extents(region);
    for (const ExPolygon &e : region)
        g.area += e.area();
    return g;
}

bool BedGeom::contains(const Polygon &hull) const
{
    const coord_t tol = certify_tolerance();
    switch (kind) {
    case Box: {
        const BoundingBox hb = get_extents(hull);
        return hb.min.x() >= box.min.x() - tol && hb.min.y() >= box.min.y() - tol && hb.max.x() <= box.max.x() + tol &&
               hb.max.y() <= box.max.y() + tol;
    }
    case Circle:
        return std::all_of(hull.points.begin(), hull.points.end(), [&](const Point &p) {
            return (p - center).cast<double>().norm() <= radius + double(tol);
        });
    case Poly:
        return diff_ex(ExPolygons{ExPolygon(hull)}, offset_ex(region, float(tol))).empty();
    }
    return false;
}

coord_t BedGeom::slide(const Polygon &hull, const Rings &hull_rings, int axis, int sign) const
{
    switch (kind) {
    case Box: {
        const BoundingBox hb = get_extents(hull);
        const coord_t     d  = sign < 0 ? hb.min[axis] - box.min[axis] : box.max[axis] - hb.max[axis];
        return std::max<coord_t>(0, d);
    }
    case Circle: return slide_distance_in_circle(hull, center, radius, axis, sign);
    case Poly: return slide_distance(hull_rings, region_rings, axis, sign);
    }
    return 0;
}

Polygons BedGeom::inside() const
{
    switch (kind) {
    case Box: return {rect(box)};
    case Circle: {
        Polygon c;
        const int n = 720;
        for (int k = 0; k < n; ++k) {
            const double a = 2. * PI * k / n;
            c.points.emplace_back(center.x() + coord_t(std::floor(radius * std::cos(a))), center.y() + coord_t(std::floor(radius * std::sin(a))));
        }
        return offset(c, -float(scaled(0.001)));
    }
    case Poly: return to_polygons(region);
    }
    return {};
}

Polygons BedGeom::outside(const BoundingBox &around) const { return diff(Polygons{rect(around)}, inside()); }

namespace {

// The margin of a bed that almost fills its bounding box, axis by axis as for a box. It is negative
// where the bed grows to let the spacing of an item reach past its edge: then the convex hull of the
// bed grows, by no more than that spacing, and the notches stay as they are, so the item itself never
// leaves the bed.
ExPolygons near_box_margin(const ExPolygons &region, coord_t shrink_x, coord_t shrink_y)
{
    BoundingBox box = get_extents(region);
    box.min += Point(shrink_x, shrink_y);
    box.max -= Point(shrink_x, shrink_y);
    if (box.min.x() >= box.max.x() || box.min.y() >= box.max.y())
        return {};
    const ExPolygons hull{ExPolygon(Geometry::convex_hull(region))};
    ExPolygons       notches = diff_ex(hull, region);
    if (const coord_t margin = std::max(shrink_x, shrink_y); margin > 0)
        notches = offset_ex(notches, float(margin));
    const ExPolygons room = intersection_ex(offset_ex(hull, -float(std::min(shrink_x, shrink_y)), jtMiter, 3.), Polygons{rect(box)});
    return diff_ex(room, notches);
}

} // namespace

bool measurable(double length) { return std::isfinite(length) && std::abs(length) <= scaled<double>(10000.); }
bool measurable(const Point &p) { return measurable(double(p.x())) && measurable(double(p.y())); }

std::optional<BedGeom> bed_geom(const BedShape &shape, const ArrangeParams &params, bool deferred)
{
    // Before anything is converted to integer coordinates.
    if (!measurable(scaled<double>(params.bed_shrink_x)) || !measurable(scaled<double>(params.bed_shrink_y)))
        return std::nullopt;
    const coord_t shrink_x = deferred ? scaled(params.bed_shrink_x) : 0, shrink_y = deferred ? scaled(params.bed_shrink_y) : 0;
    const coord_t shrink   = std::max<coord_t>(0, std::max(shrink_x, shrink_y));
    BedGeom       geom;
    switch (shape.kind) {
    case BedShape::Infinite: return std::nullopt;
    case BedShape::Box: {
        if (!measurable(shape.box.min) || !measurable(shape.box.max))
            return std::nullopt;
        const Point min = shape.box.min + Point(shrink_x, shrink_y), max = shape.box.max - Point(shrink_x, shrink_y);
        // Two sides past each other would still make a positive area.
        if (min.x() >= max.x() || min.y() >= max.y())
            return std::nullopt;
        geom = BedGeom::make_box(BoundingBox(min, max));
        break;
    }
    case BedShape::Circle:
        if (!measurable(shape.center) || !measurable(shape.radius))
            return std::nullopt;
        geom = BedGeom::make_circle(shape.center, shape.radius - double(shrink));
        break;
    case BedShape::Poly: {
        if (!std::all_of(shape.poly.points.begin(), shape.poly.points.end(), [](const Point &p) { return measurable(p); }))
            return std::nullopt;
        ExPolygons region = union_ex(ExPolygons{ExPolygon(shape.poly)});
        if (deferred && !region.empty()) {
            if (is_box_bed(shape.poly.points))
                region = near_box_margin(region, shrink_x, shrink_y);
            else if (shrink > 0)
                region = offset_ex(region, -float(shrink));
        }
        geom = BedGeom::make_poly(region);
        break;
    }
    }
    // Less than a square millimetre holds nothing, and a bed without area no arithmetic on it.
    if (!std::isfinite(geom.area) || geom.area < sqr(scaled<double>(1.)))
        return std::nullopt;
    return geom;
}

bool Budget::expired() const { return canceled() || std::chrono::steady_clock::now() > deadline; }

bool materials_valid(const std::vector<const ArrangePolygon *> &on_plate, bool allow_multi_materials)
{
    std::vector<int> temp_types;
    for (const ArrangePolygon *ap : on_plate)
        temp_types.push_back(ap->filament_temp_type);
    if (!Print::is_filaments_compatible(temp_types))
        return false;
    if (allow_multi_materials || on_plate.size() < 2)
        return true;
    // Order free: the plate is fine when one of its objects uses every filament the plate uses.
    std::vector<std::set<int>> sets;
    std::set<int>              all;
    for (const ArrangePolygon *ap : on_plate) {
        sets.emplace_back(ap->extrude_ids.begin(), ap->extrude_ids.end());
        all.insert(ap->extrude_ids.begin(), ap->extrude_ids.end());
    }
    return std::any_of(sets.begin(), sets.end(), [&](const std::set<int> &s) { return std::includes(s.begin(), s.end(), all.begin(), all.end()); });
}

Scene::Scene(const ArrangePolygons &items, const ArrangePolygons &fixed, BedGeom bed, const ArrangeParams &params)
    : m_params(params), m_bed(std::move(bed)), m_fixed(fixed)
{
    m_grid = make_grid(m_bed.bb);
    for (const ArrangePolygon &r : params.excluded_regions)
        m_every_plate.push_back(r);
    for (const ArrangePolygon &r : params.nonprefered_regions) {
        m_every_plate.push_back(r);
        m_every_plate.back().is_extrusion_cali_object = true; // may be dropped like a calibration region
    }

    int max_fixed = 0;
    for (const ArrangePolygon &f : fixed)
        if (f.bed_idx >= 0 && f.bed_idx < 10000) {
            max_fixed          = std::max(max_fixed, f.bed_idx + 1);
            m_last_fixed_plate = std::max(m_last_fixed_plate, f.bed_idx);
            m_any_calibration |= f.is_extrusion_cali_object && (f.is_virt_object || f.is_bed_exclusion);
            m_any_support |= f.has_support && !f.is_virt_object && !f.is_bed_exclusion;
        }
    for (const ArrangePolygon &r : m_every_plate)
        m_any_calibration |= r.is_extrusion_cali_object;
    m_plate_limit = std::max(MAX_NUM_PLATES, max_fixed);

    // Items of one class share their shape, angles and poses: the same footprint, or equal polygons
    // when they have none, with the same inflation and supports.
    struct Class
    {
        std::shared_ptr<PoseSet> poses;
        ExPolygons               shape;
        double                   area = 0.;
        const ArrangePolygon    *first = nullptr;
    };
    using Key = std::tuple<const void *, size_t, coord_t, bool>;
    std::map<Key, std::vector<Class>> classes;
    m_items.reserve(items.size());
    for (size_t i = 0; i < items.size(); ++i) {
        const ArrangePolygon &ap = items[i];
        Item                  it;
        it.input   = i;
        it.ap      = &ap;
        it.tall    = params.compacted_tower_growth >= 0 && ap.height > params.clearance_height_to_rod;
        it.support = ap.has_support;
        m_any_support |= it.support;
        std::set<int> ex(ap.extrude_ids.begin(), ap.extrude_ids.end());
        it.extruders.assign(ex.begin(), ex.end());

        size_t poly_hash = 0;
        for (const Point &p : ap.poly.contour.points) {
            boost::hash_combine(poly_hash, p.x());
            boost::hash_combine(poly_hash, p.y());
        }
        const Key key{static_cast<const void *>(ap.footprint.get()), poly_hash, std::max<coord_t>(0, ap.inflation), ap.has_support};
        std::vector<Class> &bucket = classes[key];
        auto                cls    = std::find_if(bucket.begin(), bucket.end(), [&](const Class &c) {
            return c.first->poly == ap.poly && item_posed(*c.first).size() == item_posed(ap).size();
        });
        if (cls == bucket.end()) {
            Class c;
            c.first = &ap;
            c.shape = item_shape(ap);
            for (const ExPolygon &e : c.shape)
                c.area += e.area();
            if (!c.shape.empty() && c.area > 0.)
                c.poses = std::make_shared<PoseSet>(c.shape, ap.poly.contour, ap.inflation, m_grid.cell, item_posed(ap));
            bucket.push_back(std::move(c));
            cls = std::prev(bucket.end());
        }
        it.valid = cls->poses != nullptr;
        it.area  = cls->area * SCALING_FACTOR * SCALING_FACTOR;
        if (it.valid) {
            it.poses = cls->poses;
            // Copies laid out the same way get the same angles.
            const Item *twin = nullptr;
            if (!m_items.empty() && m_items.back().poses == it.poses && m_items.back().ap->rotation == ap.rotation)
                twin = &m_items.back();
            if (twin) {
                it.angles1 = twin->angles1;
                it.angles2 = twin->angles2;
            } else {
                const RotationPolicy policy = rotation_policy(ap, params);
                if (policy.mode == RotationMode::ExplicitDeltas)
                    it.angles1 = it.poses->posed_angles();
                else {
                    it.angles1 = angle_schedule(policy, cls->shape, 1);
                    if (policy.mode == RotationMode::Automatic)
                        it.angles2 = angle_schedule(policy, cls->shape, 2);
                }
            }
        }
        m_items.push_back(std::move(it));
    }
}

const PlateStatic &Scene::plate(int idx) const
{
    std::lock_guard<std::mutex> lock(m_mutex);
    auto                       &slot = m_plates[idx];
    if (!slot) {
        slot = std::make_unique<PlateStatic>();
        build_plate(idx, *slot);
    }
    return *slot;
}

void Scene::build_plate(int idx, PlateStatic &out) const
{
    out.tboard = Board(m_grid.w, m_grid.h);
    if (m_any_support) {
        out.cboard = Board(m_grid.w, m_grid.h);
        out.sboard = Board(m_grid.w, m_grid.h);
    }
    const BoundingBox grid_bb(m_grid.origin, m_grid.node(m_grid.w, m_grid.h));
    uint64_t          sig = 0x5eed;
    auto add = [&](const ArrangePolygon &f) {
        if (item_shape(f).empty())
            return;
        PlacedGeometry g = placed_geometry(f);
        if (!g.bb.overlap(grid_bb) && !get_extents(g.hull).overlap(grid_bb))
            return;
        if (f.is_virt_object || f.is_bed_exclusion) {
            Obstacle o;
            o.rings       = to_rings(g.dil);
            o.shrunk      = certify_shrunk(g.dil);
            o.bb          = g.bb;
            o.dil         = std::move(g.dil);
            o.src         = &f;
            o.calibration = f.is_extrusion_cali_object;
            o.conditional = f.is_bed_exclusion;
            sig           = hash_shape(sig, o.dil);
            size_t s      = size_t(sig);
            boost::hash_combine(s, o.calibration);
            boost::hash_combine(s, o.conditional);
            if (o.conditional) {
                boost::hash_combine(s, f.bed_exclusion_extruder_id);
                boost::hash_combine(s, f.has_z_range);
                boost::hash_combine(s, f.z_min);
                boost::hash_combine(s, f.z_max);
            }
            sig = uint64_t(s);
            out.obstacles.push_back(std::move(o));
            if (f.is_wipe_tower && m_params.compacted_tower_growth >= 0) {
                const BoundingBox raw = get_extents(g.shape);
                out.towers.emplace_back(raw.min.y() + m_params.compacted_tower_growth, raw.max.y() - m_params.compacted_tower_growth);
                size_t t = size_t(sig);
                boost::hash_combine(t, out.towers.back().first);
                boost::hash_combine(t, out.towers.back().second);
                sig = uint64_t(t);
            }
        } else {
            FixedObject o;
            o.rings       = to_rings(g.dil);
            o.shrunk      = certify_shrunk(g.dil);
            o.hull        = g.hull;
            o.hull_shrunk = certify_shrunk(ExPolygons{ExPolygon(g.hull)});
            o.hull_bb     = get_extents(g.hull);
            o.hull_rings  = to_rings(g.hull);
            o.support     = f.has_support;
            o.bb          = g.bb;
            o.src         = &f;
            out.tboard.add(cells(g.dil, Point(0, 0)));
            if (m_any_support) {
                const Mask hc = cells(g.hull, Point(0, 0));
                out.cboard.add(hc);
                if (o.support)
                    out.sboard.add(hc);
            }
            o.dil = std::move(g.dil);
            out.objects.push_back(std::move(o));
        }
    };
    for (const ArrangePolygon &f : m_fixed)
        if (f.bed_idx == idx)
            add(f);
    for (const ArrangePolygon &f : m_every_plate)
        add(f);
    out.signature = sig;
}

bool Scene::applies(const Obstacle &o, const Item &item, bool drop_calibration) const
{
    if (o.calibration && drop_calibration)
        return false;
    if (o.conditional)
        return bed_exclusion_applies(*item.ap, *o.src);
    return true;
}

coord_t Scene::tower_clearance() const { return scaled(m_params.clearance_dist_to_rod); }

Mask Scene::cells(const ExPolygons &dil, const Point &t) const { return rasterize(dil, m_grid.cell, m_grid.origin - t); }

Mask Scene::cells(const Polygon &hull, const Point &t) const { return rasterize(Polygons{hull}, m_grid.cell, m_grid.origin - t); }

const Board &Scene::hboard(int plate_idx, const Item &item, bool drop_calibration) const
{
    const PlateStatic &ps = plate(plate_idx);
    std::string        key = std::to_string(plate_idx) + (drop_calibration ? "d" : "k");
    for (const Obstacle &o : ps.obstacles)
        key += applies(o, item, drop_calibration) ? '1' : '0';
    const bool banded = item.tall && !ps.towers.empty();
    if (banded)
        key += "t" + std::to_string(item.poses->inflation());

    std::lock_guard<std::mutex> lock(m_mutex);
    auto                       &slot = m_hboards[key];
    if (slot)
        return *slot;
    auto              b = std::make_unique<Board>(m_grid.w, m_grid.h);
    const BoundingBox grid_bb(m_grid.origin - Point(2 * m_grid.cell, 2 * m_grid.cell), m_grid.node(m_grid.w + 2, m_grid.h + 2));
    b->add(rasterize(m_bed.outside(grid_bb), m_grid.cell, m_grid.origin));
    for (const Obstacle &o : ps.obstacles)
        if (applies(o, item, drop_calibration))
            b->add(cells(o.dil, Point(0, 0)));
    if (banded) {
        const coord_t reach = tower_clearance() + item.poses->inflation();
        for (const auto &[y1, y2] : ps.towers)
            b->add(rasterize(Polygons{rect(BoundingBox(Point(grid_bb.min.x(), y1 - reach), Point(grid_bb.max.x(), y2 + reach)))},
                             m_grid.cell, m_grid.origin));
    }
    slot = std::move(b);
    return *slot;
}

}}}} // namespace Slic3r::arrangement::shape_aware::detail
