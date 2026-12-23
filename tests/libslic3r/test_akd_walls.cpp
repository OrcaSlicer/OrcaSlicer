#include <catch2/catch_all.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

#include "libslic3r/AkdWalls.hpp"
#include "libslic3r/Arachne/utils/ExtrusionJunction.hpp"
#include "libslic3r/Arachne/utils/ExtrusionLine.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/libslic3r.h"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

// Spacings of 0.4mm lines that may be 60% to 150% as wide.
AkdWallsParams akd_params(size_t wall_count)
{
    AkdWallsParams params;
    params.outer         = { scaled<coord_t>(0.4), scaled<coord_t>(0.24), scaled<coord_t>(0.6) };
    params.inner         = params.outer;
    params.wall_count    = wall_count;
    params.min_feature   = scaled<coord_t>(0.13);
    params.narrow_infill = scaled<coord_t>(0.8);
    params.tolerance     = scaled<coord_t>(0.002);
    return params;
}

// A 0.42mm outer and a 0.45mm inner wall printed by a 0.4mm nozzle, with precise_outer_wall and limits of 60% and 175%.
AkdWallsParams printer_params()
{
    AkdWallsParams params;
    params.outer                = { 377079, 197079, 657079 };
    params.inner                = { 407079, 197079, 657079 };
    params.wall_count           = 2;
    params.outer_wall_clearance = 21460;
    params.min_feature          = 133333;
    params.narrow_infill        = 754158;
    params.max_gap              = 597079;
    params.tolerance            = 2400;
    return params;
}

ExPolygons rectangle(double width, double height)
{
    return { ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(width, 0.), Point::new_scale(width, height), Point::new_scale(0., height) }) };
}

template<class Fn> void for_each_wall(const AkdWalls &walls, Fn &&fn)
{
    for (const Arachne::VariableWidthLines &depth : walls.walls)
        for (const Arachne::ExtrusionLine &line : depth)
            fn(line);
}

// Area extruded by the walls, in mm2.
double extruded_area(const AkdWalls &walls)
{
    double area = 0.;
    for_each_wall(walls, [&area](const Arachne::ExtrusionLine &line) {
        for (size_t i = 1; i < line.junctions.size(); ++i)
            area += unscaled((line.junctions[i].p - line.junctions[i - 1].p).cast<double>().norm()) *
                    0.5 * unscaled(double(line.junctions[i].w + line.junctions[i - 1].w));
    });
    return area;
}

double area_mm2(const ExPolygons &expolygons)
{
    return area(expolygons) * SCALING_FACTOR * SCALING_FACTOR;
}

} // namespace

TEST_CASE("AKD walls keep the nominal width where there is infill between them", "[AkdWalls]")
{
    const AkdWalls walls = generate_akd_walls(rectangle(20., 20.), akd_params(3));

    REQUIRE(walls.walls.size() == 3);
    size_t loops = 0;
    for_each_wall(walls, [&loops](const Arachne::ExtrusionLine &line) {
        ++loops;
        CHECK(line.is_closed);
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            CHECK_THAT(unscaled(junction.w), WithinAbs(0.4, 1e-6));
    });
    CHECK(loops == 3);
    CHECK_THAT(area_mm2(walls.inner_area), WithinAbs((20. - 6 * 0.4) * (20. - 6 * 0.4), 0.01));
}

TEST_CASE("AKD walls fill a part of any thickness without gaps", "[AkdWalls]")
{
    const int    wall_count = GENERATE(2, 3, 4);
    const double length     = 30.;
    // From the first thickness that one line cannot fill to the last one that has no room for infill.
    for (double thickness = 0.65; thickness < wall_count * 0.8 + 0.4; thickness += 0.05) {
        CAPTURE(wall_count, thickness);
        const AkdWalls walls = generate_akd_walls(rectangle(length, thickness), akd_params(wall_count));

        CHECK_THAT(extruded_area(walls) / (length * thickness), WithinAbs(1., 0.02));
        bool closed = true, within_limits = true;
        for_each_wall(walls, [&](const Arachne::ExtrusionLine &line) {
            closed &= line.is_closed;
            for (const Arachne::ExtrusionJunction &junction : line.junctions)
                within_limits &= unscaled(junction.w) > 0.24 - 0.006 && unscaled(junction.w) < 0.6 + 0.006;
        });
        CHECK(closed);
        CHECK(within_limits);
    }
}

TEST_CASE("AKD gives the facing sides of a neck the same wall count", "[AkdWalls]")
{
    // The right side of the neck goes on along the block above it, the left one is on its own.
    const ExPolygons part{ ExPolygon({ Point::new_scale(-7., -2.5), Point::new_scale(7., -2.5), Point::new_scale(7., 0.), Point::new_scale(1.9, 0.),
                                       Point::new_scale(1.9, 8.), Point::new_scale(-5., 8.), Point::new_scale(-5., 2.), Point::new_scale(0., 2.),
                                       Point::new_scale(0., 0.), Point::new_scale(-7., 0.) }) };
    const AkdWalls walls = generate_akd_walls(part, akd_params(3));

    CHECK_THAT((extruded_area(walls) + area_mm2(walls.inner_area)) / area_mm2(part), WithinAbs(1., 0.02));
    CHECK(area_mm2(walls.gaps) < 0.4);
}

TEST_CASE("AKD changes the inner walls before the outer ones", "[AkdWalls]")
{
    // Room for four walls of 0.4 and 0.2 more.
    const AkdWalls walls = generate_akd_walls(rectangle(30., 1.8), akd_params(3));

    REQUIRE(walls.walls.size() == 2);
    for (const Arachne::ExtrusionJunction &junction : walls.walls[0].front().junctions)
        CHECK_THAT(unscaled(junction.w), WithinAbs(0.4, 0.006));
    for (const Arachne::ExtrusionJunction &junction : walls.walls[1].front().junctions)
        CHECK_THAT(unscaled(junction.w), WithinAbs(0.5, 0.006));
}

TEST_CASE("AKD widens the walls before it adds a loop", "[AkdWalls]")
{
    // Two walls of up to 0.6 fill what the outer wall leaves of the first part, one of up to 0.75 a side fills the second.
    auto [thickness, wall_count, max_width, loops] = GENERATE(table<double, size_t, double, size_t>({ { 2.9, 4, 0.6, 3 }, { 1.4, 3, 0.75, 1 } }));
    CAPTURE(thickness);
    AkdWallsParams params = akd_params(wall_count);
    params.outer.max = params.inner.max = scaled<coord_t>(max_width);
    const AkdWalls walls = generate_akd_walls(rectangle(30., thickness), params);

    CHECK(walls.walls.size() == loops);
    CHECK_THAT(extruded_area(walls) / (30. * thickness), WithinAbs(1., 0.02));
}

TEST_CASE("AKD widens the outer walls only where that avoids gap fill", "[AkdWalls]")
{
    // The nominal walls take 1.6 and the inner walls may take 0.4 more. A strip of up to 0.6 would get gap fill.
    auto [thickness, outer_width] = GENERATE(table<double, double>({ { 1.95, 0.4 }, { 2.1, 0.462 }, { 2.17, 0.497 }, { 2.25, 0.4 } }));
    CAPTURE(thickness);
    AkdWallsParams params = akd_params(2);
    params.max_gap = scaled<coord_t>(0.6);
    const AkdWalls walls = generate_akd_walls(rectangle(30., thickness), params);

    REQUIRE(walls.walls.size() == 2);
    for (const Arachne::ExtrusionJunction &junction : walls.walls[0].front().junctions)
        CHECK_THAT(unscaled(junction.w), WithinAbs(outer_width, 0.006));
    const bool filled = thickness < 2.2;
    CHECK((area_mm2(walls.inner_area) + area_mm2(walls.gaps) < 0.01 * 30. * thickness) == filled);
}

TEST_CASE("AKD widens an outer wall generated on its own as it does with its inner walls", "[AkdWalls]")
{
    // Three strips where the outer walls shrink, stay and widen for the inner ones.
    const double thickness = GENERATE(1.3, 1.7, 2.3);
    CAPTURE(thickness);
    AkdWallsParams params = akd_params(2);
    params.max_gap = scaled<coord_t>(0.6);
    const AkdWalls together = generate_akd_walls(rectangle(30., thickness), params);
    params.wall_count  = 1;
    params.later_walls = 1;
    const AkdWalls alone = generate_akd_walls(rectangle(30., thickness), params);

    REQUIRE(together.walls.size() == 2);
    REQUIRE(alone.walls.size() == 1);
    REQUIRE(alone.walls[0].size() == together.walls[0].size());
    CHECK(alone.walls[0][0].junctions == together.walls[0][0].junctions);
}

TEST_CASE("AKD walls close a thin part up to where it joins another one", "[AkdWalls]")
{
    const double thickness = GENERATE(1.9, 2.1, 2.17);
    CAPTURE(thickness);
    // A wall standing on a wide base.
    const ExPolygons part{ ExPolygon({ Point::new_scale(-10., -8.), Point::new_scale(10., -8.), Point::new_scale(10., 0.),
                                       Point::new_scale(0.5 * thickness, 0.), Point::new_scale(0.5 * thickness, 12.),
                                       Point::new_scale(-0.5 * thickness, 12.), Point::new_scale(-0.5 * thickness, 0.), Point::new_scale(-10., 0.) }) };
    AkdWallsParams params = akd_params(2);
    params.max_gap = scaled<coord_t>(0.6);
    const AkdWalls walls = generate_akd_walls(part, params);

    // The inner walls turn into the base 0.8 below its top.
    const ExPolygons thin{ ExPolygon({ Point::new_scale(-1., -0.7), Point::new_scale(1., -0.7), Point::new_scale(1., 12.), Point::new_scale(-1., 12.) }) };
    CHECK(area_mm2(intersection_ex(walls.inner_area, thin)) < 0.01);
    CHECK(area_mm2(walls.gaps) < 0.05);
}

TEST_CASE("AKD walls change their width at the corner where a thin part ends", "[AkdWalls]")
{
    // A 2.1 thick wall on a wide base, upright and leaning by up to 45 degrees.
    const double lean = GENERATE(0., 4., -4., 7., 12., -12.);
    CAPTURE(lean);
    const double half = 0.5 * 2.1 * std::hypot(12., lean) / 12.;
    const ExPolygons part{ ExPolygon({ Point::new_scale(-10., -8.), Point::new_scale(10., -8.), Point::new_scale(10., 0.),
                                       Point::new_scale(half, 0.), Point::new_scale(half + lean, 12.),
                                       Point::new_scale(-half + lean, 12.), Point::new_scale(-half, 0.), Point::new_scale(-10., 0.) }) };
    AkdWallsParams params = akd_params(2);
    params.max_gap = scaled<coord_t>(0.6);
    const AkdWalls walls = generate_akd_walls(part, params);

    // The walls along the base are straight and nominal up to the corner, and those of the thin part are wide over its whole length.
    size_t along_base = 0, along_thin = 0;
    bool   base_nominal = true, thin_wide = true;
    for_each_wall(walls, [&](const Arachne::ExtrusionLine &line) {
        const double center = -0.2 - 0.4 * double(line.inset_idx);
        for (size_t i = 1; i < line.junctions.size(); ++i) {
            const Arachne::ExtrusionJunction &a = line.junctions[i - 1], &b = line.junctions[i];
            const Vec2d from = unscaled(a.p), to = unscaled(b.p);
            if ((to - from).norm() < 0.01)
                continue;
            if (from.y() < 0. && to.y() < 0. && from.y() > -1.5 && to.y() > -1.5 && std::abs(to.x() - from.x()) > 2. * std::abs(to.y() - from.y())) {
                ++along_base;
                base_nominal &= std::abs(from.y() - center) < 0.01 && std::abs(to.y() - center) < 0.01 &&
                                std::abs(unscaled(a.w) - 0.4) < 0.006 && std::abs(unscaled(b.w) - 0.4) < 0.006;
            } else if (std::abs(to.y() - from.y()) > 1. && std::min(from.y(), to.y()) > -1.) {
                ++along_thin;
                thin_wide &= std::min(unscaled(a.w), unscaled(b.w)) > (line.inset_idx == 0 ? 0.45 : 0.56);
            }
        }
    });
    CHECK(along_base >= 4);
    CHECK(along_thin >= 4);
    CHECK(base_nominal);
    CHECK(thin_wide);
    // Leaning, the walls of one side end before those of the other, and the wide ones still meet up to the base.
    const ExPolygons above{ ExPolygon({ Point::new_scale(-10., -0.75), Point::new_scale(15., -0.75), Point::new_scale(15., 12.), Point::new_scale(-15., 12.) }) };
    CHECK(area_mm2(intersection_ex(walls.inner_area, above)) < 0.02);
}

TEST_CASE("AKD leaves a gap that the width limits do not let it close", "[AkdWalls]")
{
    AkdWallsParams params = akd_params(2);
    params.outer = params.inner = { scaled<coord_t>(0.4), scaled<coord_t>(0.38), scaled<coord_t>(0.42) };
    const AkdWalls walls = generate_akd_walls(rectangle(30., 2.), params);

    for_each_wall(walls, [](const Arachne::ExtrusionLine &line) {
        for (const Arachne::ExtrusionJunction &junction : line.junctions) {
            CHECK(unscaled(junction.w) > 0.38 - 0.006);
            CHECK(unscaled(junction.w) < 0.42 + 0.006);
        }
    });
    CHECK(area_mm2(walls.inner_area) + area_mm2(walls.gaps) > 30. * 2. * 0.1);
}

TEST_CASE("AKD prints a part that one line can fill as a single line", "[AkdWalls]")
{
    const double thickness = GENERATE(0.3, 0.4, 0.5, 0.58);
    CAPTURE(thickness);
    const AkdWalls walls = generate_akd_walls(rectangle(30., thickness), akd_params(3));

    REQUIRE(walls.walls.size() == 1);
    REQUIRE(walls.walls.front().size() == 1);
    const Arachne::ExtrusionLine &line = walls.walls.front().front();
    CHECK_FALSE(line.is_closed);
    for (const Arachne::ExtrusionJunction &junction : line.junctions)
        CHECK_THAT(unscaled(junction.w), WithinAbs(thickness, 0.01));
    // Its round ends reach the ends of the part.
    CHECK_THAT(unscaled(double(line.getLength())), WithinAbs(30. - thickness, 0.05));
}

TEST_CASE("AKD prints thin strokes that meet without loops", "[AkdWalls]")
{
    // A letter T with strokes of 0.5, which are wider where they meet.
    const ExPolygons part{ ExPolygon({ Point::new_scale(-0.25, 0.), Point::new_scale(0.25, 0.), Point::new_scale(0.25, 4.), Point::new_scale(2., 4.),
                                       Point::new_scale(2., 4.5), Point::new_scale(-2., 4.5), Point::new_scale(-2., 4.), Point::new_scale(-0.25, 4.) }) };
    const AkdWalls walls = generate_akd_walls(part, akd_params(3));

    REQUIRE(walls.walls.size() == 1);
    CHECK(walls.walls.front().size() <= 3);
    for_each_wall(walls, [](const Arachne::ExtrusionLine &line) { CHECK_FALSE(line.is_closed); });
    CHECK_THAT(extruded_area(walls) / area_mm2(part), WithinAbs(1., 0.12));
}

TEST_CASE("AKD prints a line in a part too small for a loop", "[AkdWalls]")
{
    const ExPolygons part = GENERATE(rectangle(0.6, 0.45),
                                     ExPolygons{ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(0.7, 0.), Point::new_scale(0.35, 0.6) }) });
    const AkdWalls walls = generate_akd_walls(part, akd_params(3));

    REQUIRE(walls.walls.size() == 1);
    REQUIRE(walls.walls.front().size() == 1);
    CHECK_THAT(extruded_area(walls), WithinAbs(area_mm2(part), 0.02));
}

TEST_CASE("AKD joins a single line to the walls where a part gets wider", "[AkdWalls]")
{
    // A wedge with its tip at the origin.
    const double degrees = GENERATE(8., 14.);
    const double height  = 12. * std::tan(0.5 * degrees * PI / 180.);
    const AkdWalls walls = generate_akd_walls({ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(12., -height), Point::new_scale(12., height) }) }, akd_params(2));

    double line_end = 0., loop_end = 12.;
    for (const Arachne::ExtrusionLine &line : walls.walls.front())
        for (const Arachne::ExtrusionJunction &junction : line.junctions) {
            const double x = unscaled(junction.p.x());
            if (line.is_closed)
                loop_end = std::min(loop_end, x - 0.5 * unscaled(junction.w));
            else {
                line_end = std::max(line_end, x);
                CHECK_THAT(unscaled(junction.p.y()), WithinAbs(0., 0.02));
            }
        }
    REQUIRE(line_end > 0.);
    CHECK_THAT(line_end, WithinAbs(loop_end, 0.05));
}

TEST_CASE("AKD narrows a single line with the part", "[AkdWalls]")
{
    AkdWallsParams params = printer_params();
    params.outer.max = params.inner.max = GENERATE(597079, 657079);
    CAPTURE(params.outer.max);
    // A blade that grows from nothing to 5 mm. The exact points matter: the medial axis starts with a very short edge.
    const Point    tip(-39312945, 0), end(39978540, 2477859);
    const AkdWalls walls = generate_akd_walls({ ExPolygon({ end, tip, Point(end.x(), -end.y()) }) }, params);

    size_t lines = 0;
    for_each_wall(walls, [&](const Arachne::ExtrusionLine &line) {
        if (line.is_closed)
            return;
        ++lines;
        for (const Arachne::ExtrusionJunction &junction : line.junctions) {
            const double thickness = 2. * unscaled(end.y()) * double(junction.p.x() - tip.x()) / double(end.x() - tip.x());
            CAPTURE(thickness);
            CHECK_THAT(unscaled(junction.w), WithinAbs(std::max(thickness, unscaled(params.outer.min)), 0.07));
        }
    });
    CHECK(lines == 1);
}

TEST_CASE("AKD widens the walls in a sharp tip", "[AkdWalls]")
{
    const double degrees = GENERATE(18., 25.);
    const double height  = 12. * std::tan(0.5 * degrees * PI / 180.);
    const AkdWalls walls = generate_akd_walls({ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(12., -height), Point::new_scale(12., height) }) }, akd_params(2));

    REQUIRE(walls.walls.size() == 2);
    double widest = 0.;
    for (const Arachne::ExtrusionLine &line : walls.walls.back())
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            widest = std::max(widest, unscaled(junction.w));
    CHECK(widest > 0.5);
}

TEST_CASE("AKD outer walls stay nominal where a sharp tip gets wide enough for infill", "[AkdWalls]")
{
    const double degrees = GENERATE(20., 22., 28.);
    CAPTURE(degrees);
    const double   slope  = std::tan(0.5 * degrees * PI / 180.);
    AkdWallsParams params = printer_params();
    params.outer.max = params.inner.max = 597079;
    const AkdWalls walls = generate_akd_walls({ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(20., -20. * slope), Point::new_scale(20., 20. * slope) }) }, params);

    REQUIRE(walls.walls.size() == 2);
    REQUIRE(! walls.inner_area.empty());
    // Between 1.5mm and 3mm of thickness the inner walls fit and the infill starts.
    size_t checked = 0;
    for (const Arachne::ExtrusionJunction &junction : walls.walls[0].front().junctions)
        if (const double thickness = 2. * slope * unscaled(junction.p.x()); thickness > 1.5 && thickness < 3.) {
            ++checked;
            CHECK_THAT(unscaled(junction.w), WithinAbs(unscaled(params.outer.nominal), 0.01));
        }
    // The walls are straight there, so only their ends may be junctions.
    INFO("junctions between: " << checked);
    CHECK(checked < 4);
}

TEST_CASE("AKD gives the end of a sharp tip a line only where it is long", "[AkdWalls]")
{
    auto [degrees, lines] = GENERATE(table<double, size_t>({ { 10., 2 }, { 20., 1 }, { 22., 1 }, { 28., 1 } }));
    CAPTURE(degrees);
    const double   height = 12. * std::tan(0.5 * degrees * PI / 180.);
    const AkdWalls walls  = generate_akd_walls({ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(12., -height), Point::new_scale(12., height) }) }, printer_params());

    REQUIRE(! walls.walls.empty());
    CHECK(walls.walls[0].size() == lines);
}

TEST_CASE("AKD walls keep their width opposite a junction and around a bend", "[AkdWalls]")
{
    // Walls of 2.0 that meet as a T and as an L.
    const bool       bend = GENERATE(false, true);
    const ExPolygons part = bend ?
        ExPolygons{ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(12., 0.), Point::new_scale(12., 2.), Point::new_scale(2., 2.),
                                Point::new_scale(2., 12.), Point::new_scale(0., 12.) }) } :
        ExPolygons{ ExPolygon({ Point::new_scale(-12., 0.), Point::new_scale(12., 0.), Point::new_scale(12., 2.), Point::new_scale(1., 2.),
                                Point::new_scale(1., 12.), Point::new_scale(-1., 12.), Point::new_scale(-1., 2.), Point::new_scale(-12., 2.) }) };
    CAPTURE(bend);
    AkdWallsParams params = akd_params(2);
    params.max_gap = scaled<coord_t>(0.6);
    const AkdWalls walls = generate_akd_walls(part, params);

    CHECK(area_mm2(walls.gaps) + area_mm2(walls.inner_area) < 0.05);
    // The inner walls on the straight side.
    for (const Arachne::ExtrusionLine &line : walls.walls.back())
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            if (unscaled(junction.p.y()) < 0.9)
                CHECK_THAT(unscaled(junction.w), WithinAbs(0.6, 0.02));
}

TEST_CASE("AKD inner walls go on through a joint with a part that has none", "[AkdWalls]")
{
    // Three struts, one a little too thin for the inner walls.
    const ExPolygons part = union_ex(Polygons{
        Polygon({ Point::new_scale(-0.58, 0.), Point::new_scale(0.58, 0.), Point::new_scale(0.58, 12.), Point::new_scale(-0.58, 12.) }),
        Polygon({ Point::new_scale(0.33, -0.56), Point::new_scale(10.72, -6.56), Point::new_scale(11.35, -5.46), Point::new_scale(0.33, 0.9) }),
        Polygon({ Point::new_scale(-0.33, 0.9), Point::new_scale(-11.35, -5.46), Point::new_scale(-10.72, -6.56), Point::new_scale(0., -0.37), Point::new_scale(0.4, -0.6), Point::new_scale(0.4, 0.9) }) });
    REQUIRE(part.size() == 1);
    const AkdWalls walls = generate_akd_walls(part, akd_params(2));

    REQUIRE(walls.walls.size() == 2);
    CHECK(walls.walls.back().size() == 1);
    CHECK(area_mm2(walls.gaps) < 0.1);
}

TEST_CASE("AKD walls stay parallel to a side past the joint with a thin strut", "[AkdWalls]")
{
    const Polygon outside({ Point::new_scale(-23.4, -18.99), Point::new_scale(0., -18.99), Point::new_scale(0., -5.), Point::new_scale(-23.4, -5.) });
    // The holes beside the strut.
    const Polygons holes{
        Polygon({ Point::new_scale(-20.665, -6.54), Point::new_scale(-20.442, -6.427), Point::new_scale(-16.773, -7.22), Point::new_scale(-11.348, -13.482),
                  Point::new_scale(-13.663, -17.031), Point::new_scale(-21.732, -17.031) }),
        Polygon({ Point::new_scale(-10.2, -13.967), Point::new_scale(-6.154, -12.443), Point::new_scale(-1.396, -16.309), Point::new_scale(-1.319, -17.031),
                  Point::new_scale(-12.199, -17.031) }) };
    const AkdWalls walls = generate_akd_walls(diff_ex(Polygons{ outside }, holes), printer_params());

    size_t edges = 0;
    for (const Arachne::ExtrusionLine &line : walls.walls.back())
        for (size_t i = 1; i < line.junctions.size(); ++i) {
            const Point a = line.junctions[i - 1].p, b = line.junctions[i].p;
            if (unscaled(a.y()) < -17.3 && unscaled(b.y()) < -17.3 && std::abs(unscaled(b.x() - a.x())) > 2.) {
                ++edges;
                CHECK_THAT(unscaled(b.y() - a.y()), WithinAbs(0., 0.005));
            }
        }
    CHECK(edges > 0);
}

TEST_CASE("AKD walls that just fill a strut stay wide up to its end", "[AkdWalls]")
{
    // The strut leans, so the walls at its end face a corner. Two walls can fill 1.31416.
    const double thickness = GENERATE(1.3126, 1.3132, 1.3138);
    const auto   side      = [thickness](double y, double sign) {
        const double lean = 80.4 * PI / 180.;
        return Point::new_scale(-7. - (y - 17.) / std::tan(lean) + sign * 0.5 * thickness / std::sin(lean), y);
    };
    CAPTURE(thickness);
    const Polygon  outside({ Point::new_scale(-14., 6.), Point::new_scale(2.4, 6.), Point::new_scale(2.4, 18.957), Point::new_scale(-14., 18.957) });
    const Polygons holes{ Polygon({ Point::new_scale(-12., 17.), side(17., -1.), side(9., -1.), Point::new_scale(-12., 9.) }),
                          Polygon({ side(17., 1.), Point::new_scale(0.4, 17.), Point::new_scale(0.4, 9.), side(9., 1.) }) };
    const AkdWalls walls = generate_akd_walls(diff_ex(Polygons{ outside }, holes), printer_params());

    // Across the strut just before its end.
    const double y       = 16.8;
    size_t       crossed = 0;
    for (const Arachne::ExtrusionLine &line : walls.walls.front())
        for (size_t i = 1; i < line.junctions.size(); ++i) {
            const Arachne::ExtrusionJunction &a = line.junctions[i - 1], &b = line.junctions[i];
            const double ay = unscaled(a.p.y()), by = unscaled(b.p.y());
            if ((ay < y) == (by < y) || std::abs(unscaled(a.p.x()) + 7.) > 2.)
                continue;
            ++crossed;
            CHECK(unscaled(a.w) + (unscaled(b.w) - unscaled(a.w)) * (y - ay) / (by - ay) > 0.64);
        }
    CHECK(crossed == 2);
}

TEST_CASE("AKD walls keep their full width up to the joint with a thinner part", "[AkdWalls]")
{
    // Two inner walls fill the bar with 0.55 each and the strut with 0.3 each.
    const Polygon bar({ Point::new_scale(0., 0.), Point::new_scale(30., 0.), Point::new_scale(30., 1.9), Point::new_scale(0., 1.9) });
    const Polygon strut({ Point::new_scale(14.3, -10.), Point::new_scale(15.7, -10.), Point::new_scale(15.7, 1.), Point::new_scale(14.3, 1.) });
    const AkdWalls walls = generate_akd_walls(union_ex(Polygons{ bar, strut }), akd_params(2));

    REQUIRE(walls.walls.size() == 2);
    size_t along_bar = 0;
    for (const Arachne::ExtrusionLine &line : walls.walls.back())
        for (size_t i = 1; i < line.junctions.size(); ++i) {
            const Arachne::ExtrusionJunction &a = line.junctions[i - 1], &b = line.junctions[i];
            const double ax = unscaled(a.p.x()), bx = unscaled(b.p.x());
            if (unscaled(a.p.y()) < 0.4 || unscaled(b.p.y()) < 0.4 || std::abs(ax - bx) < 0.01 || std::min(ax, bx) < 5. || std::max(ax, bx) > 25.)
                continue;
            ++along_bar;
            CHECK_THAT(unscaled(b.p.y() - a.p.y()), WithinAbs(0., 0.005));
            CHECK_THAT(unscaled(a.w), WithinAbs(0.55, 0.01));
            CHECK_THAT(unscaled(b.w), WithinAbs(0.55, 0.01));
        }
    CHECK(along_bar > 0);
}

TEST_CASE("AKD walls widen in the pockets of a crossing without splitting", "[AkdWalls]")
{
    // At 45 degrees the walls are too thin in the middle to widen.
    auto [degrees, thickness, filled] = GENERATE(table<double, double, bool>({ { 30., 1.3, true }, { 45., 1.2, false } }));
    CAPTURE(degrees);
    Polygon bar({ Point::new_scale(-8., -0.5 * thickness), Point::new_scale(8., -0.5 * thickness), Point::new_scale(8., 0.5 * thickness), Point::new_scale(-8., 0.5 * thickness) });
    Polygon other = bar;
    other.rotate(degrees * PI / 180.);
    AkdWallsParams params = printer_params();
    params.outer.max = params.inner.max = 597079;
    const AkdWalls walls = generate_akd_walls(union_ex(Polygons{ bar, other }), params);

    REQUIRE(walls.walls.size() == 2);
    CHECK(walls.walls[0].size() == 1);
    CHECK(walls.walls[1].size() == 1);
    if (filled)
        CHECK(area_mm2(walls.inner_area) < 0.1);
}

TEST_CASE("AKD inner walls close the neck between a corner and a side", "[AkdWalls]")
{
    // The nominal walls leave a strip of 0.25 in both necks: between the left side and a hole, and between the corners of two holes.
    const double neck = 1.86, radius = 4.;
    const auto   hole = [radius](double center) {
        Polygon hexagon;
        for (int i = 0; i < 6; ++i)
            hexagon.points.push_back(Point::new_scale(center + radius * std::cos(-i * PI / 3.), radius * std::sin(-i * PI / 3.)));
        return hexagon;
    };
    ExPolygon part({ Point::new_scale(0., -10.), Point::new_scale(26., -10.), Point::new_scale(26., 10.), Point::new_scale(0., 10.) });
    part.holes = { hole(neck + radius), hole(2. * neck + 3. * radius) };
    AkdWallsParams params = printer_params();
    params.outer.min = params.inner.min = 257079;
    params.outer.max = params.inner.max = 597079;
    const AkdWalls walls = generate_akd_walls({ part }, params);

    const auto open_area = [&walls](double from) {
        const ExPolygons window{ ExPolygon({ Point::new_scale(from, -0.2), Point::new_scale(from + 1.86, -0.2), Point::new_scale(from + 1.86, 0.2), Point::new_scale(from, 0.2) }) };
        return area_mm2(intersection_ex(walls.inner_area, window)) + area_mm2(intersection_ex(walls.gaps, window));
    };
    CHECK(open_area(0.) < 0.01);
    CHECK(open_area(neck + 2. * radius) > 0.04);

    // Only the inner walls widen, and only in the neck.
    REQUIRE(walls.walls.size() == 2);
    for (size_t depth = 0; depth < 2; ++depth)
        for (const Arachne::ExtrusionLine &line : walls.walls[depth])
            for (const Arachne::ExtrusionJunction &junction : line.junctions)
                if (depth == 0 || std::abs(unscaled(junction.p.y())) > 2.)
                    CHECK_THAT(unscaled(junction.w), WithinAbs(unscaled(depth == 0 ? params.outer.nominal : params.inner.nominal), 0.006));
}

TEST_CASE("AKD cuts the wall at a sharp corner only where the other walls fill the space", "[AkdWalls]")
{
    auto [degrees, thickness, cut] = GENERATE(table<double, double, bool>({ { 60., 1.3, true }, { 45., 1.6, false } }));
    CAPTURE(degrees);
    Polygon bar({ Point::new_scale(-8., -0.5 * thickness), Point::new_scale(8., -0.5 * thickness), Point::new_scale(8., 0.5 * thickness), Point::new_scale(-8., 0.5 * thickness) });
    Polygon other = bar;
    other.rotate(degrees * PI / 180.);
    AkdWallsParams params = printer_params();
    params.outer.max = params.inner.max = 597079;
    const AkdWalls walls = generate_akd_walls(union_ex(Polygons{ bar, other }), params);

    // The corner between the bars, and how far the centerline of the outer wall runs from it into the crossing.
    const double half   = 0.5 * degrees * PI / 180.;
    const double corner = 0.5 * thickness / std::sin(half);
    const Vec2d  at     = corner * Vec2d(std::cos(half), std::sin(half));
    double       reach  = 0.;
    REQUIRE(walls.walls.size() == 2);
    for (const Arachne::ExtrusionLine &line : walls.walls[0])
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            if (const Vec2d point = unscaled(junction.p); (point - at).norm() < 0.6)
                reach = std::max(reach, corner - point.norm());
    CAPTURE(reach);
    CHECK((reach < 0.7 * unscaled(params.outer.nominal)) == cut);
    CHECK(area_mm2(walls.inner_area) < 0.02);
}

TEST_CASE("AKD walls stay at the maximum width where they leave only a slit", "[AkdWalls]")
{
    // Two walls can fill 1.2.
    const auto [thickness, width] = GENERATE(table<double, double>({ { 1.24, 0.6 }, { 1.32, 0.4 } }));
    CAPTURE(thickness);
    for_each_wall(generate_akd_walls(rectangle(30., thickness), akd_params(1)), [width = width](const Arachne::ExtrusionLine &line) {
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            if (std::abs(unscaled(junction.p.x()) - 15.) < 12.)
                CHECK_THAT(unscaled(junction.w), WithinAbs(width, 0.006));
    });
}
