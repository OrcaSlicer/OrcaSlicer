#include <catch2/catch_all.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/Arrange.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Geometry/ConvexHull.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/ShapeAwareArrange.hpp"
#include "libslic3r/ShapeAwareArrange/Raster.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/ModelArrange.hpp"
#include "libslic3r/ShapeAwareArrange/Scene.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <initializer_list>
#include <limits>
#include <memory>
#include <ratio>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::arrangement;

namespace {

using Pts = std::vector<std::pair<double, double>>;

Polygon poly_mm(const Pts &pts)
{
    Polygon p;
    for (const auto &[x, y] : pts)
        p.points.emplace_back(scaled(x), scaled(y));
    if (p.area() < 0)
        p.reverse();
    return p;
}

// An item nesting by `shape`, with its convex hull as the polygon the convex hull arranger sees.
ArrangePolygon shaped(const ExPolygons &shape, double spacing_mm = 0.)
{
    ArrangePolygon ap;
    Polygons       contours;
    for (const ExPolygon &e : shape)
        contours.push_back(e.contour);
    ap.poly      = ExPolygon(Geometry::convex_hull(contours));
    auto fp      = std::make_shared<ArrangeFootprint>();
    fp->shape    = shape;
    ap.footprint = fp;
    ap.inflation = scaled(spacing_mm / 2.);
    ap.bed_idx   = 0;
    return ap;
}

ArrangePolygon shaped(const Polygon &p, double spacing_mm = 0.) { return shaped(ExPolygons{ExPolygon(p)}, spacing_mm); }

ExPolygons l_shape(double size, double arm)
{
    return {ExPolygon(poly_mm({{0, 0}, {size, 0}, {size, arm}, {arm, arm}, {arm, size}, {0, size}}))};
}
ExPolygons u_shape(double w, double h, double t)
{
    return {ExPolygon(poly_mm({{0, 0}, {w, 0}, {w, h}, {w - t, h}, {w - t, t}, {t, t}, {t, h}, {0, h}}))};
}
ExPolygons c_shape(double w, double h, double t)
{
    return {ExPolygon(poly_mm({{0, 0}, {w, 0}, {w, t}, {t, t}, {t, h - t}, {w, h - t}, {w, h}, {0, h}}))};
}
ExPolygons t_shape(double w, double h, double t)
{
    const double a = (w - t) / 2.;
    return {ExPolygon(poly_mm({{a, 0}, {a + t, 0}, {a + t, h - t}, {w, h - t}, {w, h}, {0, h}, {0, h - t}, {a, h - t}}))};
}
ExPolygons s_shape(double w, double h, double t)
{
    // A zig-zag of three bars: bottom right, middle, top left.
    return {ExPolygon(poly_mm({{0, 0}, {w, 0}, {w, (h + t) / 2}, {t, (h + t) / 2}, {t, h - t}, {w, h - t}, {w, h}, {0, h}, {0, (h - t) / 2},
                               {w - t, (h - t) / 2}, {w - t, t}, {0, t}}))};
}
ExPolygons right_triangle(double a, double b) { return {ExPolygon(poly_mm({{0, 0}, {a, 0}, {0, b}}))}; }
Polygon    disc(double d, int n = 64)
{
    Polygon p;
    for (int i = 0; i < n; ++i) {
        const double a = 2. * PI * i / n;
        p.points.emplace_back(scaled(d / 2 * std::cos(a)), scaled(d / 2 * std::sin(a)));
    }
    return p;
}
ExPolygons ring(double outer, double inner)
{
    ExPolygon e(disc(outer));
    Polygon   hole = disc(inner);
    hole.reverse();
    e.holes.push_back(hole);
    return {e};
}

ArrangeParams quiet(double spacing_mm = 0., bool shape_aware = true)
{
    ArrangeParams p{scaled(spacing_mm)};
    p.progressind   = [](unsigned, std::string) {};
    p.shape_aware   = shape_aware;
    p.do_final_align = false;
    return p;
}

// Box bed [0, w] x [0, h] grown by `grow_mm`, as the arrange jobs grow it by the item inflation.
BoundingBox bed_mm(double w, double h, double grow_mm = 0.)
{
    return BoundingBox(Point(scaled(-grow_mm), scaled(-grow_mm)), Point(scaled(w + grow_mm), scaled(h + grow_mm)));
}
Points box_pts(const BoundingBox &b) { return {b.min, Point(b.max.x(), b.min.y()), b.max, Point(b.min.x(), b.max.y())}; }

int plates(const ArrangePolygons &items)
{
    std::set<int> s;
    for (const ArrangePolygon &ap : items)
        if (ap.bed_idx >= 0)
            s.insert(ap.bed_idx);
    return int(s.size());
}
int on_bed(const ArrangePolygons &items, int bed)
{
    return int(std::count_if(items.begin(), items.end(), [&](const ArrangePolygon &ap) { return ap.bed_idx == bed; }));
}
int unarranged(const ArrangePolygons &items)
{
    return int(std::count_if(items.begin(), items.end(), [](const ArrangePolygon &ap) { return ap.bed_idx < 0; }));
}

ArrangePolygons copies(const ArrangePolygon &ap, int n)
{
    return ArrangePolygons(size_t(n), ap);
}

void require_valid(const ArrangePolygons &items, const ArrangePolygons &fixed, const Points &bed, const ArrangeParams &params,
                   bool deferred = false)
{
    const std::vector<std::string> v = shape_aware::verify(items, fixed, bed, params, deferred);
    for (const std::string &s : v)
        UNSCOPED_INFO(s);
    REQUIRE(v.empty());
}

struct Run
{
    ArrangePolygons items;
    double          ms = 0.;
};

template<class Bed> Run run(ArrangePolygons items, const Bed &bed, ArrangeParams params, const ArrangePolygons &fixed = {})
{
    const auto t0 = std::chrono::steady_clock::now();
    arrange(items, fixed, bed, params);
    Run r;
    r.ms    = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
    r.items = std::move(items);
    return r;
}

} // namespace

TEST_CASE("Portable bit scans match a naive count", "[ShapeAwareArrange]")
{
    using namespace shape_aware::detail;
    uint64_t x = 0x9E3779B97F4A7C15ULL;
    for (int k = 0; k < 2000; ++k) {
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        const uint64_t v = k < 64 ? (uint64_t(1) << k) : x;
        int            naive_ctz = 0, naive_pop = 0;
        while (naive_ctz < 64 && !(v >> naive_ctz & 1))
            ++naive_ctz;
        for (int b = 0; b < 64; ++b)
            naive_pop += int(v >> b & 1);
        REQUIRE(count_trailing_zeros(v) == naive_ctz);
        REQUIRE(popcount(v) == naive_pop);
    }
}

TEST_CASE("Shape-aware arrange is off by default and serialized", "[ShapeAwareArrange]")
{
    ArrangeParams p;
    CHECK_FALSE(p.shape_aware);
    CHECK(p.to_json().find("\"shape_aware\":0") != std::string::npos);
    p.shape_aware = true;
    CHECK(p.to_json().find("\"shape_aware\":1") != std::string::npos);
    // Valid JSON, terminated, no trailing comma.
    const nlohmann::json parsed = nlohmann::json::parse(p.to_json());
    CHECK(parsed.at("shape_aware") == 1);
    CHECK(parsed.at("min_obj_distance").is_number());
    CHECK(shape_aware::enabled(p));
    p.is_seq_print = true;
    CHECK_FALSE(shape_aware::enabled(p));
    p.is_seq_print = false;
    p.is_belt      = true;
    CHECK_FALSE(shape_aware::enabled(p));
}

TEST_CASE("Rectangles reach the grid optimum", "[ShapeAwareArrange]")
{
    const ArrangeParams params = quiet();
    const BoundingBox   bed    = bed_mm(50, 50);
    const Run           r      = run(copies(shaped(poly_mm({{0, 0}, {10, 0}, {10, 10}, {0, 10}})), 30), bed, params);
    CHECK(on_bed(r.items, 0) == 25);
    CHECK(on_bed(r.items, 1) == 5);
    require_valid(r.items, {}, box_pts(bed), params);
}

TEST_CASE("Two L shapes interlock on a bed too small for their hulls", "[ShapeAwareArrange]")
{
    // 30 x 30 L with 10 mm arms, 2 mm apart: 2 fit in 42 x 30, their hulls never do.
    ArrangeParams     params = quiet(2.);
    params.allow_rotations = true;
    const BoundingBox bed    = bed_mm(42, 30, 1.);
    const Run         sa     = run(copies(shaped(l_shape(30, 10), 2.), 2), bed, params);
    CHECK(on_bed(sa.items, 0) == 2);
    require_valid(sa.items, {}, box_pts(bed), params);

    ArrangeParams legacy = params;
    legacy.shape_aware   = false;
    const Run lr         = run(copies(shaped(l_shape(30, 10), 2.), 2), bed, legacy);
    CHECK(on_bed(lr.items, 0) == 1);
}

TEST_CASE("Concave letters nest into each other", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = true;
    const BoundingBox bed  = bed_mm(120, 120, 0.5);
    for (const ExPolygons &shape : {u_shape(40, 30, 6), c_shape(30, 40, 6), t_shape(40, 30, 8), s_shape(30, 40, 6)}) {
        ArrangeParams legacy = params;
        legacy.shape_aware   = false;
        const Run sa         = run(copies(shaped(shape, 1.), 14), bed, params);
        const Run lr         = run(copies(shaped(shape, 1.), 14), bed, legacy);
        require_valid(sa.items, {}, box_pts(bed), params);
        CHECK(on_bed(sa.items, 0) >= on_bed(lr.items, 0));
    }
}

TEST_CASE("Plugs nest in the holes of rings, not when holes close", "[ShapeAwareArrange]")
{
    const ArrangeParams params = quiet(1.);
    const BoundingBox   bed    = bed_mm(70, 70, 0.5);
    ArrangePolygons     items  = copies(shaped(ring(60, 40), 1.), 1);
    for (const ArrangePolygon &p : copies(shaped(disc(18), 1.), 4))
        items.push_back(p);
    const Run sa = run(items, bed, params);
    CHECK(plates(sa.items) == 1);
    require_valid(sa.items, {}, box_pts(bed), params);

    // The same ring with its hole filled, as Close Holes slicing makes it, leaves no room.
    ArrangePolygons closed = copies(shaped(ExPolygons{ExPolygon(disc(60))}, 1.), 1);
    for (const ArrangePolygon &p : copies(shaped(disc(18), 1.), 4))
        closed.push_back(p);
    const Run cr = run(closed, bed, params);
    CHECK(plates(cr.items) == 2);
    require_valid(cr.items, {}, box_pts(bed), params);
}

TEST_CASE("Round and concave polygon beds use their true geometry", "[ShapeAwareArrange]")
{
    ArrangeParams params = quiet(1.);
    params.bed_shrink_x  = 0;
    params.bed_shrink_y  = 0;
    SECTION("Circle bed of 200 mm")
    {
        const CircleBed cb(Point(0, 0), scaled(100.));
        const Run       sa = run(copies(shaped(l_shape(30, 10), 1.), 20), cb, params);
        Points          pts;
        for (int i = 0; i < 360; ++i)
            pts.emplace_back(scaled(100. * std::cos(2 * PI * i / 360)), scaled(100. * std::sin(2 * PI * i / 360)));
        CHECK(on_bed(sa.items, 0) >= 15);
        require_valid(sa.items, {}, pts, params);
    }
    SECTION("Concave polygon bed")
    {
        const Polygon bed = poly_mm({{0, 0}, {200, 0}, {200, 200}, {120, 200}, {120, 80}, {80, 80}, {80, 200}, {0, 200}});
        const Run     sa  = run(copies(shaped(l_shape(30, 10), 1.), 30), bed, params);
        CHECK(on_bed(sa.items, 0) >= 20);
        require_valid(sa.items, {}, bed.points, params);
    }
}

TEST_CASE("An infinite bed falls back to the convex hull arranger", "[ShapeAwareArrange]")
{
    const ArrangeParams params = quiet(1.);
    const Run           sa     = run(copies(shaped(l_shape(30, 10), 1.), 6), InfiniteBed{}, params);
    CHECK(unarranged(sa.items) == 0);
}

TEST_CASE("Fill bed tiles right triangles in pairs", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = true;
    const BoundingBox bed  = bed_mm(200, 200, 0.5);
    const ArrangePolygon templ = shaped(right_triangle(30, 20), 1.);
    const ArrangePolygons got  = shape_aware::fill_bed(templ, {}, box_pts(bed), params);
    // A grid of bounding boxes, as the convex hull fill lays out more than 100 copies.
    const int grid = int(std::floor(201. / 31.)) * int(std::floor(201. / 21.));
    INFO("shape-aware " << got.size() << " grid " << grid);
    CHECK(double(got.size()) >= 1.8 * grid);
    CHECK(got.size() <= shape_aware::fill_bed_upper_bound(templ, {}, box_pts(bed)));
    require_valid(got, {}, box_pts(bed), params);
}

TEST_CASE("Fill bed honours the copy limit and cancel", "[ShapeAwareArrange]")
{
    ArrangeParams        params = quiet(1.);
    const BoundingBox    bed    = bed_mm(250, 250, 0.5);
    const ArrangePolygon templ  = shaped(poly_mm({{0, 0}, {10, 0}, {10, 10}, {0, 10}}), 1.);
    for (size_t limit : {size_t(99), size_t(100), size_t(101)}) {
        const ArrangePolygons got = shape_aware::fill_bed(templ, {}, box_pts(bed), params, limit);
        CHECK(got.size() == limit);
        require_valid(got, {}, box_pts(bed), params);
    }
    params.stopcondition = [] { return true; };
    CHECK(shape_aware::fill_bed(templ, {}, box_pts(bed), params).empty());
}

namespace {

double area_mm2(const ExPolygons &s)
{
    double a = 0.;
    for (const ExPolygon &e : s)
        a += e.area();
    return a * SCALING_FACTOR * SCALING_FACTOR;
}

BoundingBoxf extents_mm(const ExPolygons &s)
{
    const BoundingBox b = get_extents(s);
    return BoundingBoxf(unscaled(b.min), unscaled(b.max));
}

ModelObject *add_object(Model &model, std::initializer_list<std::pair<indexed_triangle_set, Vec3d>> parts)
{
    ModelObject *o = model.add_object();
    // add_volume() centers the mesh on the volume origin: put it back where `offset` says.
    for (const auto &[its, offset] : parts) {
        const TriangleMesh mesh(its);
        ModelVolume       *v = o->add_volume(mesh);
        v->set_offset(offset + mesh.bounding_box().center());
    }
    o->add_instance();
    return o;
}

ExPolygons footprint_of(const ModelInstance &inst, const DynamicPrintConfig &config = DynamicPrintConfig::full_print_config())
{
    return build_footprint(*capture_footprint_source(inst, config))->shape;
}

// A square frame of four bars: a 40 x 40 outline with a 20 x 20 hole.
std::initializer_list<std::pair<indexed_triangle_set, Vec3d>> frame_parts()
{
    static const std::initializer_list<std::pair<indexed_triangle_set, Vec3d>> parts{
        {its_make_cube(40, 10, 10), Vec3d(0, 0, 0)},
        {its_make_cube(40, 10, 10), Vec3d(0, 30, 0)},
        {its_make_cube(10, 20, 10), Vec3d(0, 10, 0)},
        {its_make_cube(10, 20, 10), Vec3d(30, 10, 0)}};
    return parts;
}

} // namespace

TEST_CASE("Footprints follow the instance transformation", "[ShapeAwareArrange][Footprint]")
{
    Model        model;
    ModelObject *cube = add_object(model, {{its_make_cube(10, 20, 10), Vec3d::Zero()}});
    SECTION("contain the true silhouette, at most a little grown")
    {
        const ExPolygons fp = footprint_of(*cube->instances.front());
        CHECK(area_mm2(fp) >= 200.);
        CHECK(area_mm2(fp) <= 200. * 1.05);
    }
    SECTION("drop the XY offset and the Z rotation, as get_arrange_polygon() does")
    {
        ModelInstance *inst = cube->instances.front();
        const ExPolygons straight = footprint_of(*inst);
        inst->set_offset(Vec3d(55, 66, 0));
        inst->set_rotation(Vec3d(0, 0, 0.7));
        const ExPolygons turned = footprint_of(*inst);
        CHECK(std::abs(area_mm2(turned) - area_mm2(straight)) < 1e-6);
        CHECK(extents_mm(turned).size().isApprox(extents_mm(straight).size(), 1e-6));
    }
    SECTION("scaled and mirrored")
    {
        ModelInstance *inst = cube->instances.front();
        inst->set_scaling_factor(Vec3d(2, 2, 2));
        CHECK(area_mm2(footprint_of(*inst)) == Catch::Approx(800.).epsilon(0.05));
        inst->set_scaling_factor(Vec3d(1, 1, 1));
        inst->set_mirror(Vec3d(-1, 1, 1));
        const BoundingBoxf b = extents_mm(footprint_of(*inst));
        CHECK(b.max.x() <= 0.1);
        CHECK(b.min.x() >= -10.1);
    }
    SECTION("tilted")
    {
        ModelInstance *inst = cube->instances.front();
        inst->set_rotation(Vec3d(PI / 4, 0, 0));
        // A 10 x 20 x 10 block turned 45 degrees about X shows 10 x (20 + 10) / sqrt(2).
        CHECK(extents_mm(footprint_of(*inst)).size().y() == Catch::Approx(30. / std::sqrt(2.)).epsilon(0.02));
    }
}

TEST_CASE("Footprints of multipart, sinking and hollow objects", "[ShapeAwareArrange][Footprint]")
{
    Model model;
    SECTION("multipart L keeps its concavity")
    {
        ModelObject *l = add_object(model, {{its_make_cube(30, 10, 10), Vec3d::Zero()}, {its_make_cube(10, 20, 10), Vec3d(0, 10, 0)}});
        CHECK(area_mm2(footprint_of(*l->instances.front())) == Catch::Approx(500.).epsilon(0.03));
    }
    SECTION("a sinking closed mesh is cut at the bed")
    {
        ModelObject *cone = add_object(model, {{its_make_cone(10, 20), Vec3d::Zero()}});
        cone->instances.front()->set_offset(Vec3d(0, 0, -10));
        // Half the cone stays above the bed: a disc of radius 5.
        CHECK(area_mm2(footprint_of(*cone->instances.front())) == Catch::Approx(PI * 25.).epsilon(0.06));
    }
    SECTION("coplanar parts merge")
    {
        ModelObject *two = add_object(model, {{its_make_cube(10, 10, 10), Vec3d::Zero()}, {its_make_cube(10, 10, 10), Vec3d(10, 0, 0)}});
        const ExPolygons fp = footprint_of(*two->instances.front());
        CHECK(fp.size() == 1);
        CHECK(area_mm2(fp) == Catch::Approx(200.).epsilon(0.03));
    }
    SECTION("a through hole stays open, Close Holes fills it")
    {
        ModelObject     *frame = add_object(model, frame_parts());
        const ExPolygons open  = footprint_of(*frame->instances.front());
        REQUIRE(open.size() == 1);
        CHECK(open.front().holes.size() == 1);
        DynamicPrintConfig closed = DynamicPrintConfig::full_print_config();
        closed.set_key_value("slicing_mode", new ConfigOptionEnum<SlicingMode>(SlicingMode::CloseHoles));
        const ExPolygons filled = footprint_of(*frame->instances.front(), closed);
        REQUIRE(filled.size() == 1);
        CHECK(filled.front().holes.empty());
    }
    SECTION("a negative volume never opens a hole")
    {
        ModelObject *block = add_object(model, {{its_make_cube(30, 30, 10), Vec3d::Zero()}});
        // A blind pocket from the top, its mesh centered by add_volume().
        ModelVolume *pocket = block->add_volume(TriangleMesh(its_make_cylinder(5, 8)), ModelVolumeType::NEGATIVE_VOLUME);
        pocket->set_offset(Vec3d(15, 15, 7));
        const ExPolygons fp = footprint_of(*block->instances.front());
        REQUIRE(fp.size() == 1);
        CHECK(fp.front().holes.empty());
    }
    SECTION("at most 256 points per contour")
    {
        ModelObject *ball = add_object(model, {{its_make_sphere(30, PI / 360), Vec3d::Zero()}});
        for (const ExPolygon &e : footprint_of(*ball->instances.front()))
            CHECK(e.contour.size() <= 256);
    }
}

TEST_CASE("Shape-aware arrangement keeps off obstacles", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = true;
    const BoundingBox bed  = bed_mm(150, 150, 0.5);
    ArrangePolygons   fixed;
    // Run inside each section, so every section asserts.
    auto keeps_off = [&] {
        ArrangePolygons items = copies(shaped(l_shape(30, 10), 1.), 24);
        for (ArrangePolygon &ap : items)
            ap.height = 30;
        const Run sa = run(items, bed, params, fixed);
        CHECK(unarranged(sa.items) == 0);
        require_valid(sa.items, fixed, box_pts(bed), params);
    };
    SECTION("a prime tower")
    {
        ArrangePolygon tower = shaped(poly_mm({{100, 100}, {140, 100}, {140, 140}, {100, 140}}));
        tower.footprint      = nullptr;
        tower.is_virt_object = true;
        tower.is_wipe_tower  = true;
        fixed.push_back(tower);
        keeps_off();
    }
    SECTION("a compacted prime tower keeps tall objects out of its Y span")
    {
        ArrangePolygon tower = shaped(poly_mm({{100, 60}, {140, 60}, {140, 90}, {100, 90}}));
        tower.footprint      = nullptr;
        tower.is_virt_object = true;
        tower.is_wipe_tower  = true;
        fixed.push_back(tower);
        params.compacted_tower         = true;
        params.compacted_tower_growth  = scaled(2.);
        params.clearance_height_to_rod = 20;
        params.clearance_dist_to_rod   = 5;
        keeps_off();
    }
    SECTION("an exclusion area and a fixed object on plate 2")
    {
        ArrangePolygon zone = shaped(poly_mm({{0, 0}, {60, 0}, {60, 60}, {0, 60}}));
        zone.footprint      = nullptr;
        zone.is_virt_object = true;
        params.excluded_regions.push_back(zone);
        ArrangePolygon other = shaped(l_shape(30, 10), 1.);
        other.translation    = Point(scaled(70.), scaled(70.));
        other.bed_idx        = 1;
        fixed.push_back(other);
        keeps_off();
    }
}

TEST_CASE("Shape-aware arrangement is deterministic, serial or parallel", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = true;
    const BoundingBox bed  = bed_mm(180, 180, 0.5);
    ArrangePolygons   items;
    for (int i = 0; i < 8; ++i) {
        items.push_back(shaped(l_shape(30, 10), 1.));
        items.push_back(shaped(u_shape(40, 30, 6), 1.));
        items.push_back(shaped(right_triangle(30, 20), 1.));
        items.push_back(shaped(ring(30, 18), 1.));
        items.push_back(shaped(disc(12), 1.));
    }
    const Run first = run(items, bed, params);
    require_valid(first.items, {}, box_pts(bed), params);
    auto same = [](const ArrangePolygons &a, const ArrangePolygons &b) {
        for (size_t i = 0; i < a.size(); ++i)
            if (a[i].bed_idx != b[i].bed_idx || a[i].translation != b[i].translation || a[i].rotation != b[i].rotation || a[i].itemid != b[i].itemid)
                return false;
        return true;
    };
    for (int k = 0; k < 19; ++k)
        CHECK(same(first.items, run(items, bed, params).items));
    ArrangeParams serial = params;
    serial.parallel      = false;
    CHECK(same(first.items, run(items, bed, serial).items));
}

TEST_CASE("A layout over two plates is deterministic, serial or parallel", "[ShapeAwareArrange]")
{
    // Too much for one plate, so two are the fewest possible, and the convex hull arranger, which may fill
    // the first of them more, always gets to finish.
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = true;
    const BoundingBox bed  = bed_mm(100, 100, 0.5);
    ArrangePolygons   items;
    double            grown = 0.;
    for (int i = 0; i < 34; ++i) {
        const double w = 14. + (i * 7) % 13, h = 12. + (i * 5) % 11;
        items.push_back(shaped(poly_mm({{0, 0}, {w, 0}, {w, h}, {0, h}}), 1.));
        items.back().itemid = i;
        grown += (w + 1.) * (h + 1.);
    }
    REQUIRE(grown > 101. * 101.);
    const Run first = run(items, bed, params);
    CHECK(unarranged(first.items) == 0);
    CHECK(plates(first.items) == 2);
    require_valid(first.items, {}, box_pts(bed), params);
    ArrangeParams serial = params;
    serial.parallel      = false;
    for (int k = 0; k < 6; ++k) {
        const Run again = run(items, bed, k % 2 == 0 ? serial : params);
        for (size_t i = 0; i < items.size(); ++i) {
            CHECK(again.items[i].bed_idx == first.items[i].bed_idx);
            CHECK(again.items[i].translation == first.items[i].translation);
            CHECK(again.items[i].rotation == first.items[i].rotation);
        }
    }
}

TEST_CASE("Shape-aware arrangement cancels without touching the items", "[ShapeAwareArrange]")
{
    ArrangeParams    params = quiet(1.);
    std::atomic<int> polls{0};
    params.stopcondition = [&polls] { return ++polls > 3; };
    ArrangePolygons items = copies(shaped(l_shape(30, 10), 1.), 40);
    for (size_t i = 0; i < items.size(); ++i)
        items[i].translation = Point(coord_t(i), 0);
    const ArrangePolygons before = items;
    CHECK_FALSE(shape_aware::arrange(items, {}, shape_aware::classify_bed(box_pts(bed_mm(150, 150))), params, false));
    for (size_t i = 0; i < items.size(); ++i) {
        CHECK(items[i].translation == before[i].translation);
        CHECK(items[i].bed_idx == before[i].bed_idx);
    }
}

TEST_CASE("Items too big for the bed stay unarranged with dense ids", "[ShapeAwareArrange]")
{
    const ArrangeParams params = quiet(1.);
    ArrangePolygons     items  = copies(shaped(l_shape(30, 10), 1.), 3);
    items.push_back(shaped(poly_mm({{0, 0}, {500, 0}, {500, 10}, {0, 10}}), 1.));
    const Run r = run(items, bed_mm(100, 100, 0.5), params);
    CHECK(r.items.back().bed_idx == UNARRANGED);
    CHECK(unarranged(r.items) == 1);
    std::set<int> ids;
    for (const ArrangePolygon &ap : r.items)
        ids.insert(ap.itemid);
    CHECK(ids == std::set<int>{0, 1, 2, 3});
}

TEST_CASE("Fill bed never does worse than a grid of bounding boxes", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = true;
    const BoundingBox    bed   = bed_mm(200, 200, 0.5);
    const ArrangePolygon templ = shaped(poly_mm({{0, 0}, {10, 0}, {10, 10}, {0, 10}}), 1.);
    const ArrangePolygons got  = shape_aware::fill_bed(templ, {}, box_pts(bed), params);
    CHECK(got.size() >= 18 * 18);
    require_valid(got, {}, box_pts(bed), params);
}

namespace {

// An independent check of a layout with plain Clipper calls, none of verify()'s code: grown shapes of
// real objects on one plate never overlap (less a hundredth of a millimetre of arc and rounding), and
// the convex hull of every grown item stays inside the box bed.
std::vector<std::string> oracle(const ArrangePolygons &items, const BoundingBox &bed)
{
    std::vector<std::string> out;
    std::vector<ExPolygons>  grown(items.size());
    std::vector<Polygon>     hulls(items.size());
    const float              slack = float(scaled(0.01));
    for (size_t i = 0; i < items.size(); ++i) {
        if (items[i].bed_idx < 0)
            continue;
        ExPolygons shape = items[i].footprint ? items[i].footprint->shape : ExPolygons{items[i].poly};
        for (ExPolygon &e : shape) {
            e.rotate(items[i].rotation);
            e.translate(items[i].translation);
        }
        Polygon poly = items[i].poly.contour;
        poly.rotate(items[i].rotation);
        poly.translate(items[i].translation);
        const float inflation = float(std::max<coord_t>(0, items[i].inflation));
        // Round joins, as the true offset; their chords only cut inside it.
        grown[i]              = inflation > slack ? offset_ex(shape, inflation - slack, jtRound, scaled(0.005)) : shape;
        Polygons all          = to_polygons(offset_ex(shape, inflation, jtRound, scaled(0.005)));
        append(all, offset(poly, inflation, jtRound, scaled(0.005)));
        hulls[i] = Geometry::convex_hull(all);
        const BoundingBox hb = get_extents(hulls[i]);
        if (hb.min.x() < bed.min.x() - slack || hb.min.y() < bed.min.y() - slack || hb.max.x() > bed.max.x() + slack ||
            hb.max.y() > bed.max.y() + slack)
            out.push_back("item " + std::to_string(i) + " leaves the bed");
    }
    for (size_t i = 0; i < items.size(); ++i)
        for (size_t j = i + 1; j < items.size(); ++j) {
            if (items[i].bed_idx < 0 || items[i].bed_idx != items[j].bed_idx)
                continue;
            const bool hull = items[i].has_support || items[j].has_support;
            const ExPolygons a = hull ? ExPolygons{ExPolygon(hulls[i])} : grown[i];
            const ExPolygons b = hull ? offset_ex(ExPolygons{ExPolygon(hulls[j])}, -2.f * slack) : grown[j];
            if (!intersection_ex(a, b).empty())
                out.push_back("items " + std::to_string(i) + " and " + std::to_string(j) + " overlap");
        }
    return out;
}

void require_oracle(const ArrangePolygons &items, const BoundingBox &bed)
{
    const std::vector<std::string> v = oracle(items, bed);
    for (const std::string &s : v)
        UNSCOPED_INFO(s);
    REQUIRE(v.empty());
}

ArrangePolygons mixed_parts(int n)
{
    ArrangePolygons items;
    for (int i = 0; items.size() < size_t(n); ++i) {
        const double k = 1. + 0.15 * (i % 5);
        switch (i % 7) {
        case 0: items.push_back(shaped(l_shape(30 * k, 10 * k), 2.)); break;
        case 1: items.push_back(shaped(u_shape(40 * k, 30 * k, 6), 2.)); break;
        case 2: items.push_back(shaped(right_triangle(30 * k, 20 * k), 2.)); break;
        case 3: items.push_back(shaped(ring(30 * k, 18 * k), 2.)); break;
        case 4: items.push_back(shaped(disc(10 * k), 2.)); break;
        case 5: items.push_back(shaped(t_shape(30 * k, 25 * k, 8), 2.)); break;
        default: items.push_back(shaped(poly_mm({{0, 0}, {15 * k, 0}, {15 * k, 8 * k}, {0, 8 * k}}), 2.)); break;
        }
    }
    return items;
}

// A concave gear of `teeth` teeth with 200 vertices or more: deep notches between them.
ExPolygons gear(double outer, double inner, int teeth)
{
    Polygon p;
    const int per = std::max(4, (200 + teeth - 1) / teeth);
    for (int t = 0; t < teeth; ++t)
        for (int k = 0; k < per; ++k) {
            const double a = 2. * PI * (t + double(k) / per) / teeth;
            const double r = k < per / 2 ? outer : inner;
            p.points.emplace_back(scaled(r * std::cos(a)), scaled(r * std::sin(a)));
        }
    return {ExPolygon(p)};
}

Points circle_pts(double r_mm)
{
    Points pts;
    for (int i = 0; i < 360; ++i)
        pts.emplace_back(scaled(r_mm * std::cos(2 * PI * i / 360)), scaled(r_mm * std::sin(2 * PI * i / 360)));
    return pts;
}

} // namespace

TEST_CASE("The independent oracle agrees with verify() on finished layouts", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = true;
    const BoundingBox bed  = bed_mm(250, 250, 1.);
    const Run         r    = run(mixed_parts(60), bed, params);
    require_valid(r.items, {}, box_pts(bed), params);
    require_oracle(r.items, bed);
    // The oracle does catch an overlap.
    ArrangePolygons bad = copies(shaped(l_shape(30, 10), 2.), 2);
    bad[1].translation  = Point(scaled(5.), 0);
    CHECK_FALSE(oracle(bad, bed).empty());
    CHECK_FALSE(shape_aware::verify(bad, {}, box_pts(bed), params).empty());
}

TEST_CASE("Concave nesting strictly beats the convex hull arranger", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = true;
    const BoundingBox bed  = bed_mm(120, 120, 0.5);
    ArrangeParams legacy   = params;
    legacy.shape_aware     = false;
    const Run sa           = run(copies(shaped(t_shape(40, 30, 8), 1.), 14), bed, params);
    const Run lr           = run(copies(shaped(t_shape(40, 30, 8), 1.), 14), bed, legacy);
    require_valid(sa.items, {}, box_pts(bed), params);
    CHECK(on_bed(sa.items, 0) > on_bed(lr.items, 0));
    CHECK(plates(sa.items) < plates(lr.items));
    require_oracle(sa.items, bed);
}

TEST_CASE("Final alignment centers the pile and stays valid", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.do_final_align  = true;
    params.allow_rotations = true;
    const BoundingBox bed  = bed_mm(200, 200, 0.5);
    const Run         r    = run(copies(shaped(l_shape(30, 10), 1.), 6), bed, params);
    require_valid(r.items, {}, box_pts(bed), params);
    BoundingBox pile;
    for (const ArrangePolygon &ap : r.items)
        pile.merge(get_extents(shape_aware::detail::placed_geometry(ap).dil));
    CHECK(std::abs(unscaled(pile.center().x() - bed.center().x())) < 3.);
    CHECK(std::abs(unscaled(pile.center().y() - bed.center().y())) < 3.);
}

TEST_CASE("Degenerate polygons stay unarranged and the others keep their own poses", "[ShapeAwareArrange]")
{
    for (bool sa : {false, true}) {
        ArrangeParams   params = quiet(1., sa);
        ArrangePolygons items  = copies(shaped(poly_mm({{0, 0}, {20, 0}, {20, 20}, {0, 20}}), 1.), 3);
        items[1].poly          = ExPolygon(Polygon{Point(0, 0), Point(scaled(10.), 0)});
        items[1].footprint     = nullptr;
        items[2].poly          = ExPolygon(poly_mm({{0, 0}, {40, 0}, {40, 10}, {0, 10}}));
        items[2].footprint     = nullptr;
        const BoundingBox bed  = bed_mm(100, 100, 0.5);
        const Run         r    = run(items, bed, params);
        INFO("shape-aware " << sa);
        CHECK(r.items[1].bed_idx == UNARRANGED);
        CHECK(r.items[0].bed_idx == 0);
        CHECK(r.items[2].bed_idx == 0);
        ArrangePolygons placed{r.items[0], r.items[2]};
        require_valid(placed, {}, box_pts(bed), quiet(1.));
    }
}

TEST_CASE("The convex hull arranger orders items strictly, empty extruder lists included", "[ShapeAwareArrange]")
{
    for (bool seq : {false, true}) {
        ArrangeParams params = quiet(1., false);
        params.is_seq_print  = seq;
        ArrangePolygons items;
        for (int i = 0; i < 40; ++i) {
            ArrangePolygon ap = shaped(poly_mm({{0, 0}, {10. + (i % 3), 0}, {10. + (i % 3), 10}, {0, 10}}), 1.);
            ap.extrude_ids    = i % 4 == 0 ? std::vector<int>{} : std::vector<int>{1 + i % 2, 3};
            ap.itemid         = i;
            items.push_back(ap);
        }
        const Run r = run(items, bed_mm(120, 120, 0.5), params);
        CHECK(unarranged(r.items) == 0);
    }
}

TEST_CASE("A sinking object keeps its whole hull on the bed, its cut silhouette apart from others", "[ShapeAwareArrange]")
{
    Model        model;
    ModelObject *cone = add_object(model, {{its_make_cone(10, 20), Vec3d::Zero()}});
    cone->instances.front()->set_offset(Vec3d(0, 0, -10));
    ArrangePolygon ap;
    cone->instances.front()->get_arrange_polygon(&ap, DynamicPrintConfig::full_print_config());
    ap.footprint = build_footprint(*capture_footprint_source(*cone->instances.front(), DynamicPrintConfig::full_print_config()));
    ap.bed_idx   = 0;
    // The cut silhouette is a disc of 10 mm, the arrange polygon the whole base of 20 mm.
    REQUIRE(extents_mm(ap.footprint->shape).size().x() < 11.);
    REQUIRE(unscaled(get_extents(ap.poly).size().x()) > 19.);
    ArrangeParams params = quiet(0.);
    SECTION("a bed the silhouette fits but the hull does not")
    {
        const Run r = run(ArrangePolygons{ap}, bed_mm(15, 15), params);
        CHECK(r.items.front().bed_idx == UNARRANGED);
    }
    SECTION("verify() checks the bed by the hull")
    {
        ArrangePolygon at = ap;
        at.translation    = Point(scaled(7.5), scaled(7.5));
        CHECK_FALSE(shape_aware::verify({at}, {}, box_pts(bed_mm(15, 15)), params).empty());
        at.translation = Point(scaled(10.5), scaled(10.5));
        CHECK(shape_aware::verify({at}, {}, box_pts(bed_mm(21, 21)), params).empty());
    }
    SECTION("two of them nest closer than their hulls allow")
    {
        // Their hulls need 40 mm one above the other; their cut silhouettes do not.
        const Run r = run(ArrangePolygons{ap, ap}, bed_mm(22, 35), params);
        CHECK(unarranged(r.items) == 0);
        CHECK(plates(r.items) == 1);
        require_valid(r.items, {}, box_pts(bed_mm(22, 35)), params);
    }
}

TEST_CASE("Beds are classified as BuildVolume classifies them", "[ShapeAwareArrange]")
{
    using K = shape_aware::BedShape;
    CHECK(shape_aware::classify_bed(box_pts(bed_mm(200, 200))).kind == K::Box);
    CHECK(shape_aware::classify_bed(circle_pts(100)).kind == K::Circle);
    // A 4-vertex diamond is no circle, and a box with a 1 mm notch is no box.
    const Polygon diamond = poly_mm({{100, 0}, {200, 100}, {100, 200}, {0, 100}});
    CHECK(shape_aware::classify_bed(diamond.points).kind == K::Poly);
    const Polygon notched = poly_mm({{0, 0}, {199, 0}, {199, 1}, {200, 1}, {200, 200}, {0, 200}});
    CHECK(shape_aware::classify_bed(notched.points).kind == K::Poly);

    ArrangeParams params = quiet(1.);
    params.bed_shrink_x = params.bed_shrink_y = 0;
    SECTION("nothing lands in the notch of a notched bed")
    {
        const Polygon deep = poly_mm({{0, 0}, {150, 0}, {150, 40}, {200, 40}, {200, 200}, {0, 200}});
        const Run     r    = run(copies(shaped(poly_mm({{0, 0}, {30, 0}, {30, 30}, {0, 30}}), 1.), 30), deep.points, params);
        require_valid(r.items, {}, deep.points, params, shape_aware::defers_bed_shrink(deep.points, params));
        for (const ArrangePolygon &ap : r.items)
            if (ap.bed_idx >= 0) {
                const BoundingBox b = get_extents(shape_aware::detail::placed_geometry(ap).hull);
                CHECK_FALSE((b.max.x() > scaled(150.) && b.min.y() < scaled(40.)));
            }
    }
    SECTION("a diamond bed keeps its corners")
    {
        const Run r = run(copies(shaped(poly_mm({{0, 0}, {20, 0}, {20, 20}, {0, 20}}), 1.), 20), diamond.points, params);
        CHECK(on_bed(r.items, 0) >= 8);
        require_valid(r.items, {}, diamond.points, params, shape_aware::defers_bed_shrink(diamond.points, params));
    }
}

TEST_CASE("Materials hold plate by plate", "[ShapeAwareArrange]")
{
    using shape_aware::detail::materials_valid;
    ArrangePolygon both = shaped(poly_mm({{0, 0}, {20, 0}, {20, 20}, {0, 20}}), 1.), one = both, two = both;
    both.extrude_ids = {1, 2};
    one.extrude_ids  = {1};
    two.extrude_ids  = {2};
    // Order free: {1, 2} covers {1} and {2}; without it they may not share a plate.
    CHECK(materials_valid({&both, &one, &two}, false));
    CHECK(materials_valid({&one, &both, &two}, false));
    CHECK_FALSE(materials_valid({&one, &two}, false));
    CHECK(materials_valid({&one, &two}, true));
    ArrangePolygon hot = one, cold = one;
    hot.filament_temp_type  = FilamentTempType::HighTemp;
    cold.filament_temp_type = FilamentTempType::LowTemp;
    CHECK_FALSE(materials_valid({&hot, &cold}, true));

    ArrangeParams params                       = quiet(1.);
    params.allow_multi_materials_on_same_plate = false;
    const BoundingBox bed                      = bed_mm(150, 150, 0.5);
    SECTION("verify() rejects a plate removing {1, 2} left with {1} and {2}")
    {
        ArrangePolygons items{one, two};
        items[1].translation = Point(scaled(60.), 0);
        CHECK_FALSE(shape_aware::verify(items, {}, box_pts(bed), params).empty());
    }
    SECTION("verify() counts what stays on the plate")
    {
        ArrangePolygon stays = two;
        stays.translation    = Point(scaled(60.), 0);
        CHECK_FALSE(shape_aware::verify({one}, {stays}, box_pts(bed), params).empty());
        stays.bed_idx = 1;
        CHECK(shape_aware::verify({one}, {stays}, box_pts(bed), params).empty());
    }
    SECTION("verify() counts a plate only fixed objects are left on")
    {
        ArrangePolygon stays_one = one, stays_two = two, moved = both;
        stays_one.bed_idx = stays_two.bed_idx = 0;
        stays_two.translation                 = Point(scaled(60.), 0);
        moved.translation                     = Point(0, scaled(60.));
        moved.bed_idx                         = 0;
        CHECK(shape_aware::verify({moved}, {stays_one, stays_two}, box_pts(bed), params).empty());
        // {1, 2} gone to the next plate, {1} and {2} may not share the first one.
        moved.bed_idx = 1;
        CHECK(shape_aware::verify({moved}, {stays_one, stays_two}, box_pts(bed), params).size() == 1);
        // A keep-out area has no material.
        stays_two.is_virt_object = true;
        CHECK(shape_aware::verify({moved}, {stays_one, stays_two}, box_pts(bed), params).empty());
    }
    SECTION("a mixed subset arranges valid, ruin and recreate included")
    {
        ArrangePolygons items;
        for (int i = 0; i < 30; ++i)
            items.push_back(i % 3 == 0 ? both : i % 3 == 1 ? one : two);
        const Run r = run(items, bed, params);
        CHECK(unarranged(r.items) == 0);
        require_valid(r.items, {}, box_pts(bed), params);
    }
    SECTION("incompatible filaments go to separate plates")
    {
        const Run r = run(ArrangePolygons{hot, cold, hot, cold}, bed, params);
        CHECK(unarranged(r.items) == 0);
        CHECK(plates(r.items) == 2);
        require_valid(r.items, {}, box_pts(bed), params);
    }
}

TEST_CASE("Objects with supports keep their hulls apart", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(2.);
    params.allow_rotations = true;
    SECTION("supported L shapes do not interlock")
    {
        const BoundingBox bed = bed_mm(42, 30, 1.);
        ArrangePolygon    l   = shaped(l_shape(30, 10), 2.);
        l.has_support         = true;
        const Run r           = run(copies(l, 2), bed, params);
        CHECK(on_bed(r.items, 0) == 1);
        require_valid(r.items, {}, box_pts(bed), params);
        require_oracle(r.items, bed);
        // One with supports is enough.
        ArrangePolygons mixed{shaped(l_shape(30, 10), 2.), l};
        CHECK(on_bed(run(mixed, bed, params).items, 0) == 1);
    }
    SECTION("a supported plug stays out of a ring")
    {
        // No room beside the ring: the plug nests in its hole, unless it has supports.
        const BoundingBox bed   = bed_mm(64, 64, 0.5);
        ArrangePolygons   items = copies(shaped(ring(60, 40), 1.), 1);
        items.push_back(shaped(disc(18), 1.));
        CHECK(plates(run(items, bed, quiet(1.)).items) == 1);
        items.back().has_support = true;
        const Run r = run(items, bed, quiet(1.));
        CHECK(plates(r.items) == 2);
        require_valid(r.items, {}, box_pts(bed), quiet(1.));
    }
}

TEST_CASE("Fill bed keeps fixed angles and explicit poses", "[ShapeAwareArrange]")
{
    const BoundingBox bed = bed_mm(150, 150, 0.5);
    SECTION("a fixed asymmetric triangle never turns")
    {
        ArrangeParams params   = quiet(1.);
        params.allow_rotations = false;
        ArrangePolygon templ   = shaped(right_triangle(30, 20), 1.);
        templ.rotation         = 0.3;
        const ArrangePolygons got = shape_aware::fill_bed(templ, {}, box_pts(bed), params);
        REQUIRE_FALSE(got.empty());
        for (const ArrangePolygon &ap : got)
            CHECK(std::abs(ap.rotation - 0.3) < 1e-6);
        require_valid(got, {}, box_pts(bed), params);
    }
    SECTION("explicit poses without their half turn")
    {
        ArrangeParams  params = quiet(1.);
        params.allow_rotations = true;
        ArrangePolygon templ  = shaped(right_triangle(30, 20), 1.);
        auto           fp     = std::make_shared<ArrangeFootprint>(*templ.footprint);
        fp->rigid             = false;
        ExPolygons turned     = fp->shape;
        expolygons_rotate(turned, PI / 2);
        fp->posed      = {{0., fp->shape}, {PI / 2, turned}};
        templ.footprint = fp;
        ArrangePolygons got;
        REQUIRE_NOTHROW(got = shape_aware::fill_bed(templ, {}, box_pts(bed), params));
        REQUIRE_FALSE(got.empty());
        for (const ArrangePolygon &ap : got)
            CHECK((std::abs(ap.rotation) < 1e-6 || std::abs(ap.rotation - PI / 2) < 1e-6));
        require_valid(got, {}, box_pts(bed), params);
    }
}

TEST_CASE("Fill bed fills around fixed objects and keep-outs", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = true;
    const BoundingBox bed  = bed_mm(150, 150, 0.5);
    ArrangePolygons   fixed;
    ArrangePolygon    block = shaped(poly_mm({{50, 50}, {100, 50}, {100, 100}, {50, 100}}), 1.);
    block.bed_idx           = 0;
    fixed.push_back(block);
    ArrangePolygon zone = shaped(poly_mm({{0, 120}, {150, 120}, {150, 150}, {0, 150}}));
    zone.footprint      = nullptr;
    zone.is_virt_object = true;
    fixed.push_back(zone);
    const ArrangePolygons got = shape_aware::fill_bed(shaped(l_shape(20, 6), 1.), fixed, box_pts(bed), params);
    CHECK(got.size() > 10);
    require_valid(got, fixed, box_pts(bed), params);
}

TEST_CASE("Fill bed's upper bound never undercounts", "[ShapeAwareArrange]")
{
    // A 1 x 1 mm square grown by 5 mm takes 1 + 20 + 25 pi mm^2: about 122 on a 110 x 111 mm bed.
    ArrangePolygon templ = shaped(poly_mm({{0, 0}, {1, 0}, {1, 1}, {0, 1}}));
    templ.inflation      = scaled(5.);
    CHECK(shape_aware::fill_bed_upper_bound(templ, {}, box_pts(bed_mm(110, 111))) >= 105);
    ArrangePolygon empty;
    CHECK(shape_aware::fill_bed_upper_bound(empty, {}, box_pts(bed_mm(110, 111))) == 0);
    CHECK(shape_aware::fill_bed_upper_bound(templ, {}, Points{}) == 0);
    // A round bed given by few points is the circle through them, not the smaller polygon.
    Points coarse;
    for (int i = 0; i < 16; ++i)
        coarse.emplace_back(scaled(100. * std::cos(2 * PI * i / 16)), scaled(100. * std::sin(2 * PI * i / 16)));
    REQUIRE(shape_aware::classify_bed(coarse).kind == shape_aware::BedShape::Circle);
    const ArrangePolygon square = shaped(poly_mm({{0, 0}, {10, 0}, {10, 10}, {0, 10}}));
    CHECK(shape_aware::fill_bed_upper_bound(square, {}, coarse) == 314);
}

TEST_CASE("A bed with no room left takes nothing", "[ShapeAwareArrange]")
{
    ArrangeParams params       = quiet(1.);
    bool          failed       = false;
    params.on_failure          = [&failed](const std::string &) { failed = true; };
    ArrangePolygons items      = copies(shaped(l_shape(30, 10), 1.), 3);
    items[1].translation       = Point(scaled(5.), scaled(7.));
    const Polygon   diamond    = poly_mm({{100, 0}, {200, 100}, {100, 200}, {0, 100}});
    // Run inside each section, so every section asserts.
    auto takes_nothing = [&](const Points &bed) {
        const Run r = run(items, bed, params);
        CHECK(failed);
        for (size_t i = 0; i < items.size(); ++i)
            CHECK(r.items[i].translation == items[i].translation);
        CHECK(shape_aware::fill_bed(items.front(), {}, bed, params).empty());
        CHECK_FALSE(shape_aware::verify(items, {}, bed, params, shape_aware::defers_bed_shrink(bed, params)).empty());
    };
    SECTION("a circle smaller than its margin")
    {
        params.bed_shrink_x = params.bed_shrink_y = 150.f;
        takes_nothing(circle_pts(100));
    }
    SECTION("a polygon eroded away")
    {
        params.bed_shrink_x = params.bed_shrink_y = 90.f;
        takes_nothing(diamond.points);
    }
    SECTION("points on a line") { takes_nothing({Point(0, 0), Point(scaled(50.), 0), Point(scaled(100.), 0), Point(scaled(200.), 0)}); }
}

TEST_CASE("A bed or margin that is no usable size is refused before any arranger runs", "[ShapeAwareArrange]")
{
    using shape_aware::BedShape;
    const float           inf_f = std::numeric_limits<float>::infinity(), nan_f = std::numeric_limits<float>::quiet_NaN();
    const double          inf = std::numeric_limits<double>::infinity(), nan = std::numeric_limits<double>::quiet_NaN();
    ArrangeParams         params = quiet(1.);
    int                   failures = 0, progress = 0;
    params.on_failure            = [&failures](const std::string &) { ++failures; };
    params.progressind           = [&progress](unsigned, std::string) { ++progress; };
    params.stopcondition         = [&progress]() { ++progress; return false; };
    ArrangePolygons       items  = copies(shaped(l_shape(30, 10), 1.), 3);
    items[1].translation         = Point(scaled(5.), scaled(7.));
    // Nothing moved, and neither arranger ever asked whether to stop.
    auto refused = [&](const auto &bed) {
        failures = progress = 0;
        const Run r         = run(items, bed, params);
        CHECK(failures == 1);
        CHECK(progress == 0);
        for (size_t i = 0; i < items.size(); ++i) {
            CHECK(r.items[i].translation == items[i].translation);
            CHECK(r.items[i].bed_idx == items[i].bed_idx);
        }
    };
    SECTION("the radius of a round bed")
    {
        for (double radius : {inf, -inf, nan, 1e300, 0., -scaled<double>(100.)}) {
            INFO("radius " << radius);
            BedShape shape;
            shape.kind   = BedShape::Circle;
            shape.radius = radius;
            CHECK_FALSE(shape_aware::has_room(shape, params, false));
            CHECK_FALSE(shape_aware::verify(items, {}, shape, params).empty());
            refused(CircleBed(Point(0, 0), radius));
        }
        CHECK(shape_aware::has_room(shape_aware::classify_bed(circle_pts(100)), params, true));
    }
    SECTION("a margin, whatever the bed")
    {
        const Polygon diamond = poly_mm({{100, 0}, {200, 100}, {100, 200}, {0, 100}});
        for (float margin : {inf_f, -inf_f, nan_f, std::numeric_limits<float>::max()})
            for (const Points &bed : {box_pts(bed_mm(200, 200)), circle_pts(100), diamond.points})
                for (bool x : {true, false}) {
                    INFO("margin " << margin << (x ? " in x" : " in y") << ", bed of " << bed.size() << " points");
                    params.bed_shrink_x = x ? margin : 1.f;
                    params.bed_shrink_y = x ? 1.f : margin;
                    refused(bed);
                    CHECK(shape_aware::fill_bed(items.front(), {}, bed, params).empty());
                    CHECK_FALSE(shape_aware::verify(items, {}, bed, params, shape_aware::defers_bed_shrink(bed, params)).empty());
                }
    }
    SECTION("coordinates past any bed")
    {
        const coord_t far = std::numeric_limits<coord_t>::max() - 1;
        refused(Points{Point(-far, -far), Point(far, -far), Point(far, far), Point(-far, far)});
        refused(BoundingBox(Point(-far, -far), Point(far, far)));
    }
    SECTION("a box turned inside out")
    {
        BoundingBox flipped;
        flipped.min = Point(scaled(60.), scaled(60.));
        flipped.max = Point(scaled(40.), scaled(40.));
        refused(flipped);
    }
    SECTION("a rectangular bed its margin leaves nothing of")
    {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_key_value("printable_area", new ConfigOptionPoints({{0, 0}, {100, 0}, {100, 200}, {0, 200}}));
        // Both sides past each other, one side only, exactly nothing left, and no number.
        for (const auto &[x, y] : std::vector<std::pair<float, float>>{{120.f, 120.f}, {60.f, 1.f}, {50.f, 50.f}, {nan_f, 1.f}, {1.f, inf_f}}) {
            INFO("margins " << x << ", " << y);
            params.bed_shrink_x = x;
            params.bed_shrink_y = y;
            const Points bed    = get_shrink_bedpts(&config, params);
            REQUIRE(bed.size() == 4);
            CHECK(Polygon(bed).area() == 0.);
            refused(bed);
            CHECK(shape_aware::fill_bed(items.front(), {}, bed, params).empty());
        }
        // A margin that leaves room is taken as before.
        params.bed_shrink_x = 5.f;
        params.bed_shrink_y = 10.f;
        const BoundingBox left(get_shrink_bedpts(&config, params));
        CHECK(left.min == Point(scaled(5.), scaled(10.)));
        CHECK(left.max == Point(scaled(95.), scaled(190.)));
    }
}

TEST_CASE("Beds keep their own outline and margin", "[ShapeAwareArrange]")
{
    ArrangeParams params = quiet(2.);
    SECTION("a polygon given as one is not the circle around it")
    {
        Polygon bed;
        for (int i = 0; i < 16; ++i)
            bed.points.emplace_back(scaled(100. * std::cos(2 * PI * i / 16)), scaled(100. * std::sin(2 * PI * i / 16)));
        const Run r = run(copies(shaped(poly_mm({{0, 0}, {20, 0}, {20, 20}, {0, 20}}), 2.), 80), bed, params);
        CHECK(on_bed(r.items, 0) > 30);
        const ExPolygons inside = offset_ex(ExPolygon(bed), float(scaled(0.01)));
        for (const ArrangePolygon &ap : r.items)
            if (ap.bed_idx >= 0)
                CHECK(diff_ex(shape_aware::detail::placed_geometry(ap).dil, inside).empty());
    }
    // A corner cut off and a notch, small enough for the bed to count as a box.
    const Polygon near_box = poly_mm({{0, 0}, {199, 0}, {200, 1}, {200, 200}, {104, 200}, {104, 198}, {100, 198}, {100, 200}, {0, 200}});
    REQUIRE(is_box_bed(near_box.points));
    REQUIRE(shape_aware::defers_bed_shrink(near_box.points, params));
    SECTION("a part that fills an almost rectangular bed fits, its spacing past the edge")
    {
        params.bed_shrink_x = -1.f;
        params.bed_shrink_y = GENERATE(-1.f, 3.f);
        INFO("margin " << params.bed_shrink_y);
        const Run r = run(ArrangePolygons{shaped(poly_mm({{0, 0}, {199.9, 0}, {199.9, 150}, {0, 150}}), 2.)}, near_box.points, params);
        REQUIRE(r.items.front().bed_idx == 0);
        require_valid(r.items, {}, near_box.points, params, true);
        CHECK(diff_ex(shape_aware::detail::placed_geometry(r.items.front()).shape, offset_ex(ExPolygon(near_box), float(scaled(0.01)))).empty());
    }
    SECTION("the notches of a grown bed stay closed")
    {
        params.bed_shrink_x = params.bed_shrink_y = -1.f;
        ArrangePolygon at = shaped(poly_mm({{0, 0}, {60, 0}, {60, 50}, {0, 50}}), 2.);
        at.translation    = Point(scaled(70.), scaled(149.9));
        CHECK_FALSE(shape_aware::verify({at}, {}, near_box.points, params, true).empty());
        at.translation = Point(scaled(5.), scaled(149.9));
        CHECK(shape_aware::verify({at}, {}, near_box.points, params, true).empty());
    }
}

TEST_CASE("Items do not turn to their explicit poses with rotation off", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = false;
    ArrangePolygon ap      = shaped(poly_mm({{0, 0}, {60, 0}, {60, 20}, {0, 20}}), 1.);
    auto           fp      = std::make_shared<ArrangeFootprint>(*ap.footprint);
    fp->rigid              = false;
    ExPolygons turned      = fp->shape;
    expolygons_rotate(turned, PI / 2);
    fp->posed    = {{0., fp->shape}, {PI / 2, turned}};
    ap.footprint = fp;
    CHECK(shape_aware::rotation_policy(ap, params).mode == shape_aware::RotationMode::Fixed);
    // The bed takes it turned only.
    const BoundingBox bed = bed_mm(40, 80, 0.5);
    CHECK(run(ArrangePolygons{ap}, bed, params).items.front().bed_idx == UNARRANGED);
    CHECK(shape_aware::fill_bed(ap, {}, box_pts(bed), params).empty());
    // An angle without a pose of its own stays as well.
    ap.rotation = 0.3;
    const Run r = run(copies(ap, 3), bed_mm(150, 150, 0.5), params);
    CHECK(unarranged(r.items) == 0);
    for (const ArrangePolygon &item : r.items)
        CHECK(std::abs(item.rotation - 0.3) < 1e-6);
    params.allow_rotations = true;
    ap.rotation            = 0.;
    CHECK(run(ArrangePolygons{ap}, bed, params).items.front().bed_idx == 0);
}

TEST_CASE("A shape far off its pivot reaches every corner of the bed", "[ShapeAwareArrange]")
{
    ExPolygons far_off = {ExPolygon(poly_mm({{200, 200}, {220, 200}, {220, 220}, {200, 220}}))};
    const BoundingBox bed = bed_mm(40, 40);
    const Run         r   = run(copies(shaped(far_off), 4), bed, quiet());
    CHECK(on_bed(r.items, 0) == 4);
    require_valid(r.items, {}, box_pts(bed), quiet());
}

TEST_CASE("An empty plate with other obstacles is still tried", "[ShapeAwareArrange]")
{
    const BoundingBox bed = bed_mm(100, 100, 0.5);
    ArrangePolygon    wall = shaped(poly_mm({{0, 0}, {100, 0}, {100, 100}, {0, 100}}));
    wall.footprint         = nullptr;
    wall.is_virt_object    = true;
    wall.bed_idx           = 0;
    const Run r            = run(copies(shaped(l_shape(30, 10), 1.), 3), bed, quiet(1.), ArrangePolygons{wall});
    CHECK(unarranged(r.items) == 0);
    CHECK(on_bed(r.items, 1) == 3);
    require_valid(r.items, {wall}, box_pts(bed), quiet(1.));
}

TEST_CASE("Conditional exclusions and calibration regions", "[ShapeAwareArrange]")
{
    const BoundingBox bed = bed_mm(100, 100, 0.5);
    SECTION("an exclusion for nozzle 1 keeps out parts of nozzle 1 only")
    {
        ArrangePolygon zone            = shaped(poly_mm({{0, 0}, {100, 0}, {100, 50}, {0, 50}}));
        zone.footprint                 = nullptr;
        zone.is_bed_exclusion          = true;
        zone.bed_exclusion_extruder_id = 0;
        zone.bed_idx                   = 0;
        ArrangePolygon a = shaped(poly_mm({{0, 0}, {40, 0}, {40, 40}, {0, 40}}), 1.), b = a;
        a.bed_exclusion_extruder_ids = {0};
        b.bed_exclusion_extruder_ids = {1};
        const Run r = run(ArrangePolygons{a, a, b, b}, bed, quiet(1.), ArrangePolygons{zone});
        require_valid(r.items, {zone}, box_pts(bed), quiet(1.));
        CHECK(on_bed(r.items, 0) == 4);
        // Parts of nozzle 1 stay above the zone.
        for (size_t i = 0; i < 2; ++i)
            if (r.items[i].bed_idx == 0)
                CHECK(get_extents(shape_aware::detail::placed_geometry(r.items[i]).dil).min.y() >= scaled(50.) - scaled(0.01));
    }
    SECTION("a calibration region gives way when nothing fits otherwise")
    {
        ArrangePolygon cali           = shaped(poly_mm({{0, 0}, {100, 0}, {100, 100}, {0, 100}}));
        cali.footprint                = nullptr;
        cali.is_virt_object           = true;
        cali.is_extrusion_cali_object = true;
        cali.bed_idx                  = 0;
        ArrangeParams params          = quiet(1.);
        params.nonprefered_regions    = {cali};
        const Run r                   = run(copies(shaped(l_shape(30, 10), 1.), 2), bed, params);
        CHECK(unarranged(r.items) == 0);
        require_valid(r.items, {}, box_pts(bed), params);
    }
}

TEST_CASE("Transformed models arrange by their footprints and pass the checks", "[ShapeAwareArrange][Footprint]")
{
    Model        model;
    ModelObject *l = add_object(model, {{its_make_cube(30, 10, 10), Vec3d::Zero()}, {its_make_cube(10, 20, 10), Vec3d(0, 10, 0)}});
    l->instances.front()->set_scaling_factor(Vec3d(1.2, 0.9, 1.));
    l->instances.front()->set_rotation(Vec3d(0., 0., 0.4));
    ArrangePolygon ap;
    l->instances.front()->get_arrange_polygon(&ap, DynamicPrintConfig::full_print_config());
    ap.footprint = build_footprint(*capture_footprint_source(*l->instances.front(), DynamicPrintConfig::full_print_config()));
    ap.inflation = scaled(1.);
    ap.bed_idx   = 0;
    ArrangeParams params   = quiet(2.);
    params.allow_rotations = true;
    const BoundingBox bed  = bed_mm(120, 120, 1.);
    const Run         r    = run(copies(ap, 12), bed, params);
    CHECK(unarranged(r.items) == 0);
    require_valid(r.items, {}, box_pts(bed), params);
    require_oracle(r.items, bed);
}

TEST_CASE("Fill bed copies hold one instance of their source", "[ShapeAwareArrange]")
{
    Model        model;
    ModelObject *object = add_object(model, {{its_make_cube(10, 20, 5), Vec3d::Zero()}});
    object->name        = "part";
    object->add_instance()->set_offset(Vec3d(40, 0, 0));
    object->add_instance()->set_offset(Vec3d(80, 0, 0));
    object->instances[1]->set_scaling_factor(Vec3d(2, 2, 2));
    object->instances[2]->set_rotation(Vec3d(0, 0, 1.));
    ArrangePolygon ap;
    ap.translation = Point(scaled(150.), scaled(30.));
    ap.rotation    = 0.5;
    ap.itemid      = 7;
    SECTION("as copies")
    {
        ModelInstance *copy = add_fill_copy(model, *object, *object->instances[1], ap, false);
        REQUIRE(model.objects.size() == 2);
        CHECK(model.objects.back()->instances.size() == 1);
        CHECK(model.objects.back()->name == "part 7");
        CHECK(copy->get_scaling_factor().isApprox(Vec3d(2, 2, 2)));
        CHECK(copy->get_offset().head<2>().isApprox(Vec2d(150., 30.)));
        CHECK(std::abs(copy->get_rotation().z() - 0.5) < 1e-9);
        CHECK(object->instances.size() == 3);
    }
    SECTION("as instances")
    {
        ModelInstance *copy = add_fill_copy(model, *object, *object->instances[2], ap, true);
        CHECK(model.objects.size() == 1);
        CHECK(object->instances.size() == 4);
        CHECK(copy->get_offset().head<2>().isApprox(Vec2d(150., 30.)));
    }
}

TEST_CASE("The job deadline holds and the result stays valid", "[ShapeAwareArrange]")
{
    ArrangeParams params   = quiet(1.);
    params.allow_rotations = true;
    const BoundingBox    bed   = bed_mm(250, 250, 1.);
    const ArrangePolygons       items = mixed_parts(100);
    const shape_aware::BedShape shape = shape_aware::classify_bed(box_pts(bed));
    shape_aware::Control        control;
    bool                        incomplete = false;
    control.cut_incomplete                 = &incomplete;
    SECTION("a search cut short says so")
    {
        for (int ms : {0, 100}) {
            ArrangePolygons cut = items;
            const auto      t0  = std::chrono::steady_clock::now();
            control.deadline    = t0 + std::chrono::milliseconds(ms);
            REQUIRE(shape_aware::arrange(cut, {}, shape, params, false, control));
            CHECK(std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() < 2.);
            require_valid(cut, {}, box_pts(bed), params);
            // Every part fits a bed, so only the deadline can leave one out.
            CHECK(incomplete == (unarranged(cut) > 0));
            if (ms == 0)
                CHECK(incomplete);
        }
    }
    SECTION("an item that fits nowhere is no cut")
    {
        ArrangePolygons few = copies(shaped(l_shape(30, 10), 1.), 3);
        few.push_back(shaped(poly_mm({{0, 0}, {500, 0}, {500, 10}, {0, 10}}), 1.));
        incomplete = true;
        REQUIRE(shape_aware::arrange(few, {}, shape, params, false, control));
        CHECK(unarranged(few) == 1);
        CHECK_FALSE(incomplete);
    }
    SECTION("out of time, the convex hull arranger places every item")
    {
        params.deadline   = std::chrono::steady_clock::now() - std::chrono::seconds(1);
        bool failed       = false;
        params.on_failure = [&failed](const std::string &) { failed = true; };
        const ArrangePolygons few = mixed_parts(20);
        const Run             r   = run(few, bed, params);
        CHECK_FALSE(failed);
        CHECK(unarranged(r.items) == 0);
        require_valid(r.items, {}, box_pts(bed), params);
        // The user's cancel still stops it, with nothing moved.
        params.stopcondition = [] { return true; };
        const Run canceled   = run(few, bed, params);
        CHECK_FALSE(failed);
        for (size_t i = 0; i < few.size(); ++i)
            CHECK(canceled.items[i].translation == few[i].translation);
    }
}

// A prism over a contour star-shaped around the origin.
static indexed_triangle_set extruded(const Polygon &c, float height)
{
    indexed_triangle_set its;
    const int            n = int(c.size());
    for (const Point &p : c.points) {
        its.vertices.emplace_back(float(unscaled(p.x())), float(unscaled(p.y())), 0.f);
        its.vertices.emplace_back(float(unscaled(p.x())), float(unscaled(p.y())), height);
    }
    its.vertices.emplace_back(0.f, 0.f, 0.f);
    its.vertices.emplace_back(0.f, 0.f, height);
    const int c0 = 2 * n, c1 = 2 * n + 1;
    for (int k = 0; k < n; ++k) {
        const int a = 2 * k, b = 2 * ((k + 1) % n);
        its.indices.emplace_back(a, b, b + 1);
        its.indices.emplace_back(a, b + 1, a + 1);
        its.indices.emplace_back(c0, b, a);
        its.indices.emplace_back(c1, a + 1, b + 1);
    }
    return its;
}

TEST_CASE("Footprint simplification holds the whole shape", "[ShapeAwareArrange][Footprint]")
{
    // Far more than 256 points before simplification: a fine gear, and one whose teeth are too coarse to
    // close within the largest tolerance and whose convex hull has more than 256 points too.
    const ExPolygons teeth = GENERATE(gear(40, 30, 120), gear(200, 190, 300));
    Model            model;
    ModelObject     *g = model.add_object();
    g->add_volume(TriangleMesh(extruded(teeth.front().contour, 5.f)));
    g->add_instance();
    const ExPolygons fp = footprint_of(*g->instances.front());
    REQUIRE_FALSE(fp.empty());
    for (const ExPolygon &e : fp) {
        CHECK(e.contour.size() <= 256);
        for (const Polygon &h : e.holes)
            CHECK(h.size() <= 256);
    }
    // Whatever the simplification, the footprint holds the projected shape.
    ExPolygons projected = teeth;
    const BoundingBox pb = get_extents(projected), fb = get_extents(fp);
    translate(projected, fb.center() - pb.center());
    CHECK(diff_ex(projected, offset_ex(fp, float(scaled(0.05)))).empty());
}

// Run with: libslic3r_tests "[.benchmark]"
TEST_CASE("Shape-aware arrangement benchmark", "[.benchmark]")
{
    struct Case
    {
        std::string     name;
        ArrangePolygons items;
        Points          bed;
        ArrangeParams   params;
    };
    ArrangeParams rot = quiet(1.);
    rot.allow_rotations = true;
    ArrangeParams flat_beds = rot;
    flat_beds.bed_shrink_x = flat_beds.bed_shrink_y = 0;
    const BoundingBox b120 = bed_mm(120, 120, 0.5), b250 = bed_mm(250, 250, 1.), b70 = bed_mm(70, 70, 0.5);
    const Polygon     concave = poly_mm({{0, 0}, {200, 0}, {200, 200}, {120, 200}, {120, 80}, {80, 80}, {80, 200}, {0, 200}});
    ArrangePolygons   ring_plugs = copies(shaped(ring(60, 40), 1.), 1);
    for (const ArrangePolygon &p : copies(shaped(disc(18), 1.), 4))
        ring_plugs.push_back(p);
    std::vector<Case> cases{
        {"triangles 30x20 x40, 120x120", copies(shaped(right_triangle(30, 20), 1.), 40), box_pts(b120), rot},
        {"L 30x30 x24, 120x120", copies(shaped(l_shape(30, 10), 1.), 24), box_pts(b120), rot},
        {"T 40x30 x14, 120x120", copies(shaped(t_shape(40, 30, 8), 1.), 14), box_pts(b120), rot},
        {"L x40, circle bed 200", copies(shaped(l_shape(30, 10), 1.), 40), circle_pts(100), flat_beds},
        {"L x40, concave polygon bed", copies(shaped(l_shape(30, 10), 1.), 40), concave.points, flat_beds},
        {"ring 60/40 + 4 plugs 18, 70x70", ring_plugs, box_pts(b70), quiet(1.)},
        {"200-vertex concave gear x40, 250x250", copies(shaped(gear(20, 13, 10), 2.), 40), box_pts(b250), rot},
        {"mixed x100, 250x250", mixed_parts(100), box_pts(b250), rot},
        {"mixed x150, 250x250", mixed_parts(150), box_pts(b250), rot},
    };
    std::printf("\n| case | legacy on plate 1 | legacy plates | legacy unplaced | legacy violations | legacy ms | shape-aware on plate 1 | plates | unplaced | violations | scene ms | construct ms | improve ms | compact ms | align ms | solver ms | arrange() total ms |\n");
    std::printf("|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|---|\n");
    for (Case &c : cases) {
        const bool deferred = shape_aware::defers_bed_shrink(c.bed, c.params);
        // The convex hull arranger alone, as with shape-aware arrangement off.
        ArrangeParams legacy = c.params;
        legacy.shape_aware   = false;
        ArrangePolygons lr   = c.items;
        auto            t0   = std::chrono::steady_clock::now();
        arrange(lr, {}, c.bed, legacy);
        const double lms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        // The shape-aware solver alone, for its phases.
        ArrangePolygons      sa = c.items;
        shape_aware::Timings t;
        shape_aware::Control control;
        control.timings = &t;
        shape_aware::arrange(sa, {}, shape_aware::classify_bed(c.bed), c.params, deferred, control);
        // What the jobs run: both against one deadline, certified, the better kept.
        ArrangePolygons full = c.items;
        t0                   = std::chrono::steady_clock::now();
        arrange(full, {}, c.bed, c.params);
        const double total = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const int    lv    = int(shape_aware::verify(lr, {}, c.bed, c.params, deferred).size());
        const int    sv    = int(shape_aware::verify(full, {}, c.bed, c.params, deferred).size());
        std::printf("| %s | %d | %d | %d | %d | %.0f | %d | %d | %d | %d | %.0f | %.0f | %.0f | %.0f | %.0f | %.0f | %.0f |\n", c.name.c_str(),
                    on_bed(lr, 0), plates(lr), unarranged(lr), lv, lms, on_bed(full, 0), plates(full), unarranged(full), sv, t.scene,
                    t.construct, t.improve, t.compact, t.align, t.total, total);
        CHECK(sv == 0);
        CHECK(unarranged(full) == 0);
        CHECK(total <= shape_aware::TIME_LIMIT_S * 1000.);
    }

    // Fill bed: the convex hull fill grids bounding boxes past 100 copies.
    std::printf("\n| fill bed | legacy grid | shape-aware | upper bound | ms | violations |\n|---|---|---|---|---|---|\n");
    struct FillCase
    {
        std::string    name;
        ArrangePolygon templ;
        double         w, h;
    };
    const ArrangePolygon square = shaped(poly_mm({{0, 0}, {10, 0}, {10, 10}, {0, 10}}), 1.);
    for (const FillCase &c : {FillCase{"triangle 30x20, 200x200", shaped(right_triangle(30, 20), 1.), 30, 20},
                              FillCase{"L 30x30, 200x200", shaped(l_shape(30, 10), 1.), 30, 30},
                              FillCase{"T 40x30, 200x200", shaped(t_shape(40, 30, 8), 1.), 40, 30},
                              FillCase{"square 10x10, 200x200", square, 10, 10}}) {
        const BoundingBox b   = bed_mm(200, 200, 0.5);
        const auto        t0  = std::chrono::steady_clock::now();
        const auto        got = shape_aware::fill_bed(c.templ, {}, box_pts(b), rot);
        const double      ms  = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
        const int         grid = int(std::floor(201. / (c.w + 1.))) * int(std::floor(201. / (c.h + 1.)));
        const size_t      v    = shape_aware::verify(got, {}, box_pts(b), rot).size();
        std::printf("| %s | %d | %zu | %zu | %.0f | %zu |\n", c.name.c_str(), grid, got.size(), shape_aware::fill_bed_upper_bound(c.templ, {}, box_pts(b)),
                    ms, v);
        CHECK(v == 0);
        CHECK(ms <= shape_aware::TIME_LIMIT_S * 1000.);
    }

    // Footprint extraction of a mesh of a million triangles.
    Model        model;
    ModelObject *ball = model.add_object();
    ball->add_volume(TriangleMesh(its_make_sphere(40, PI / 500)));
    ball->add_instance();
    const size_t tris = ball->volumes.front()->mesh().its.indices.size();
    const auto   t0   = std::chrono::steady_clock::now();
    const auto   fp   = build_footprint(*capture_footprint_source(*ball->instances.front(), DynamicPrintConfig::full_print_config()));
    std::printf("\nfootprint of %zu triangles: %.0f ms, %zu contour points\n", tris,
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count(), fp->shape.front().contour.size());
}
