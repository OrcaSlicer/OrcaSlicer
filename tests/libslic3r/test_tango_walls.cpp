#include <catch2/catch_all.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <utility>
#include <vector>

#include "libslic3r/Arachne/utils/ExtrusionJunction.hpp"
#include "libslic3r/Arachne/utils/ExtrusionLine.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TangoWalls.hpp"
#include "libslic3r/libslic3r.h"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;
using Catch::Matchers::WithinRel;

namespace {

// Spacings of 0.4mm lines that may be 60% to 150% as wide.
TangoWallsParams tango_params(size_t wall_count)
{
    TangoWallsParams params;
    params.outer         = { scaled<coord_t>(0.4), scaled<coord_t>(0.24), scaled<coord_t>(0.6) };
    params.inner         = params.outer;
    params.wall_count    = wall_count;
    params.min_feature   = scaled<coord_t>(0.13);
    params.min_step      = params.min_feature;
    params.narrow_infill = scaled<coord_t>(0.8);
    return params;
}

// A 0.42mm outer and a 0.45mm inner wall printed by a 0.4mm nozzle, with precise_outer_wall and limits of 60% and 175%.
TangoWallsParams printer_params()
{
    TangoWallsParams params;
    params.outer                = { 377079, 197079, 657079 };
    params.inner                = { 407079, 197079, 657079 };
    params.wall_count           = 2;
    params.outer_wall_clearance = 21460;
    params.min_feature          = 90413;
    params.min_step             = 133333;
    params.narrow_infill        = 754158;
    params.max_gap              = 597079;
    return params;
}

// The same with the default limits of 75% and 160%.
TangoWallsParams default_params()
{
    TangoWallsParams params = printer_params();
    params.outer.min = params.inner.min = 257079;
    params.outer.max = params.inner.max = 597079;
    return params;
}

// A 0.62mm outer and inner wall printed by a 0.6mm nozzle, with limits of 75% and 160%.
TangoWallsParams wide_nozzle_params()
{
    TangoWallsParams params;
    params.outer                = { 555619, 385619, 895619 };
    params.inner                = params.outer;
    params.wall_count           = 2;
    params.outer_wall_clearance = 32190;
    params.min_feature          = 135619;
    params.min_step             = 200000;
    params.narrow_infill        = 1111239;
    params.max_gap              = 895619;
    return params;
}

// A 0.4mm nozzle for the outer wall and a 0.8mm one for the inner walls and gap fill.
TangoWallsParams two_nozzle_params()
{
    TangoWallsParams params = printer_params();
    params.outer                = { 368496, 248496, 588496 };
    params.inner                = { 844496, 548496, 1228496 };
    params.outer_wall_clearance = 0;
    params.narrow_infill        = 1576991;
    params.max_gap              = 1228496;
    return params;
}

// The lines of gap fill of that 0.8mm nozzle.
const TangoWallsParams::Width gap_line_limits = { 844496, 548496, 1688992 };

Polygon box(double min_x, double min_y, double max_x, double max_y)
{
    return Polygon({ Point::new_scale(min_x, min_y), Point::new_scale(max_x, min_y), Point::new_scale(max_x, max_y), Point::new_scale(min_x, max_y) });
}

// The least and the greatest width of the outer walls between two places along x.
std::pair<coord_t, coord_t> outer_widths(const TangoWalls &walls, double min_x, double max_x)
{
    std::pair<coord_t, coord_t> out{ std::numeric_limits<coord_t>::max(), 0 };
    for (const Arachne::ExtrusionLine &wall : walls.walls.front())
        for (const Arachne::ExtrusionJunction &junction : wall.junctions)
            if (const double x = unscaled(double(junction.p.x())); x > min_x && x < max_x)
                out = { std::min(out.first, junction.w), std::max(out.second, junction.w) };
    return out;
}

ExPolygons rectangle(double width, double height)
{
    return { ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(width, 0.), Point::new_scale(width, height), Point::new_scale(0., height) }) };
}

template<class Fn> void for_each_wall(const TangoWalls &walls, Fn &&fn)
{
    for (const Arachne::VariableWidthLines &depth : walls.walls)
        for (const Arachne::ExtrusionLine &line : depth)
            fn(line);
}

// Area extruded by the walls, in mm2.
double extruded_area(const TangoWalls &walls)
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

Polygon circle(const Vec2d &center, double radius, int facets = 32)
{
    Polygon out;
    for (int i = 0; i < facets; ++i)
        out.points.push_back(Point::new_scale(center.x() + radius * std::cos(2. * PI * i / facets), center.y() + radius * std::sin(2. * PI * i / facets)));
    return out;
}

// Length of the centerlines outside of a part, in mm.
double length_outside(const TangoWalls &walls, const ExPolygons &part)
{
    Polylines lines;
    for_each_wall(walls, [&lines](const Arachne::ExtrusionLine &line) {
        Points &points = lines.emplace_back().points;
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            points.push_back(junction.p);
    });
    double length = 0.;
    for (const Polyline &line : diff_pl(lines, offset_ex(part, scaled<float>(0.01))))
        length += unscaled(line.length());
    return length;
}

// What the walls print with their round ends.
Polygons printed(const TangoWalls &walls)
{
    Polygons out;
    for_each_wall(walls, [&out](const Arachne::ExtrusionLine &line) {
        for (size_t i = 1; i < line.junctions.size(); ++i)
            if (const Arachne::ExtrusionJunction &a = line.junctions[i - 1], &b = line.junctions[i]; a.p != b.p)
                append(out, offset(Polyline(a.p, b.p), 0.25f * float(a.w + b.w), jtRound, 2., etOpenRound));
    });
    return out;
}

// Area of a part that no wall covers and no infill or gap fill would, in mm2.
double open_area(const TangoWalls &walls, const ExPolygons &part)
{
    Polygons covered = printed(walls);
    append(covered, to_polygons(walls.inner_area));
    append(covered, to_polygons(walls.gaps));
    return area_mm2(opening_ex(diff_ex(to_polygons(part), covered), scaled<float>(0.025)));
}

// A closed wall of one width along a box.
Arachne::ExtrusionLine box_wall(double min_x, double min_y, double max_x, double max_y, double width, size_t inset_idx)
{
    Arachne::ExtrusionLine wall(inset_idx, false);
    wall.is_closed = true;
    for (const Vec2d &corner : { Vec2d(min_x, min_y), Vec2d(min_x, max_y), Vec2d(max_x, max_y), Vec2d(max_x, min_y), Vec2d(min_x, min_y) })
        wall.junctions.emplace_back(Point::new_scale(corner.x(), corner.y()), scaled<coord_t>(width), coord_t(inset_idx));
    return wall;
}

size_t wall_count(const TangoWalls &walls)
{
    size_t count = 0;
    for_each_wall(walls, [&count](const Arachne::ExtrusionLine &) { ++count; });
    return count;
}

Polygons printed(const ThickPolylines &lines)
{
    Polygons out;
    for (const ThickPolyline &line : lines)
        for (const ThickLine &piece : line.thicklines()) {
            append(out, offset(Polyline(piece.a, piece.b), float(0.25 * (piece.a_width + piece.b_width))));
            out.push_back(circle(unscaled(piece.b), 0.5 * unscaled(piece.b_width)));
        }
    return out;
}

// What the walls and the lines of gap fill leave open, in mm2.
double open_area_with_lines(const TangoWalls &walls, const ExPolygons &part)
{
    Polygons covered = printed(walls);
    append(covered, to_polygons(walls.inner_area));
    for (const ExPolygon &gap : walls.gaps)
        append(covered, printed(tango_gap_lines(gap, gap_line_limits)));
    return area_mm2(opening_ex(diff_ex(to_polygons(part), covered), scaled<float>(0.025)));
}

// A joint of a truss: two diagonals go down from a hole in the top bar.
ExPolygons truss_joint(double top, double left, double right)
{
    Polygons   shape{ box(-11., -0.5 * top, 11., 0.5 * top), circle(Vec2d(0., 0.), 1.9, 64) };
    const auto add_diagonal = [&shape](double x, double thickness) {
        append(shape, offset(Polyline(Point(0, 0), Point::new_scale(x, -9.5)), scaled<float>(0.5 * thickness)));
    };
    add_diagonal(-5.5, left);
    add_diagonal(5.5, right);
    return diff_ex(closing(shape, scaled<float>(0.8), jtRound, scaled<double>(0.005)), Polygons{ circle(Vec2d(0., 0.), 0.9, 64) });
}

} // namespace

TEST_CASE("Tango walls keep the nominal width where there is infill between them", "[TangoWalls]")
{
    const TangoWalls walls = generate_tango_walls(rectangle(20., 20.), tango_params(3));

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

TEST_CASE("Tango walls fill a part of any thickness without gaps", "[TangoWalls]")
{
    const int    wall_count = GENERATE(2, 3, 4);
    const double length     = 30.;
    // From the first thickness that one line cannot fill to the last one that has no room for infill.
    for (double thickness = 0.65; thickness < wall_count * 0.8 + 0.4; thickness += 0.05) {
        CAPTURE(wall_count, thickness);
        const TangoWalls walls = generate_tango_walls(rectangle(length, thickness), tango_params(wall_count));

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

TEST_CASE("Tango gives the facing sides of a neck the same wall count", "[TangoWalls]")
{
    // The right side of the neck goes on along the block above it, the left one is on its own.
    const ExPolygons part{ ExPolygon({ Point::new_scale(-7., -2.5), Point::new_scale(7., -2.5), Point::new_scale(7., 0.), Point::new_scale(1.9, 0.),
                                       Point::new_scale(1.9, 8.), Point::new_scale(-5., 8.), Point::new_scale(-5., 2.), Point::new_scale(0., 2.),
                                       Point::new_scale(0., 0.), Point::new_scale(-7., 0.) }) };
    const TangoWalls walls = generate_tango_walls(part, tango_params(3));

    CHECK_THAT((extruded_area(walls) + area_mm2(walls.inner_area)) / area_mm2(part), WithinAbs(1., 0.02));
    CHECK(area_mm2(walls.gaps) < 0.4);
}

TEST_CASE("Tango changes the inner walls before the outer ones", "[TangoWalls]")
{
    // Room for four walls of 0.4 and 0.2 more.
    const TangoWalls walls = generate_tango_walls(rectangle(30., 1.8), tango_params(3));

    REQUIRE(walls.walls.size() == 2);
    for (const Arachne::ExtrusionJunction &junction : walls.walls[0].front().junctions)
        CHECK_THAT(unscaled(junction.w), WithinAbs(0.4, 0.006));
    for (const Arachne::ExtrusionJunction &junction : walls.walls[1].front().junctions)
        CHECK_THAT(unscaled(junction.w), WithinAbs(0.5, 0.006));
}

TEST_CASE("Tango widens the walls before it adds a loop", "[TangoWalls]")
{
    // Two walls of up to 0.6 fill what the outer wall leaves of the first part, one of up to 0.75 a side fills the second.
    auto [thickness, wall_count, max_width, loops] = GENERATE(table<double, size_t, double, size_t>({ { 2.9, 4, 0.6, 3 }, { 1.4, 3, 0.75, 1 } }));
    CAPTURE(thickness);
    TangoWallsParams params = tango_params(wall_count);
    params.outer.max = params.inner.max = scaled<coord_t>(max_width);
    const TangoWalls walls = generate_tango_walls(rectangle(30., thickness), params);

    CHECK(walls.walls.size() == loops);
    CHECK_THAT(extruded_area(walls) / (30. * thickness), WithinAbs(1., 0.02));
}

TEST_CASE("Tango fills a thin part with the preferred count of walls", "[TangoWalls]")
{
    // The outer walls leave 0.9, 1.15, 1.8 and 2.1. Two walls more would be 0.225 wide in the first part, which is below the minimum.
    using Count = TangoWallCount;
    auto [thickness, preference, loops, width] = GENERATE(table<double, Count, size_t, double>({
        { 1.7, Count::Fewest, 2, 0.45 },   { 1.7, Count::Balanced, 2, 0.45 },    { 1.7, Count::Most, 2, 0.45 },
        { 1.95, Count::Fewest, 2, 0.575 }, { 1.95, Count::Balanced, 3, 0.2875 }, { 1.95, Count::Most, 3, 0.2875 },
        { 2.6, Count::Fewest, 3, 0.45 },   { 2.6, Count::Balanced, 3, 0.45 },    { 2.6, Count::Most, 4, 0.3 },
        { 2.9, Count::Fewest, 3, 0.525 },  { 2.9, Count::Balanced, 4, 0.35 },    { 2.9, Count::Most, 4, 0.35 } }));
    CAPTURE(thickness, int(preference));
    TangoWallsParams params = tango_params(4);
    params.wall_count_preference = preference;
    const TangoWalls walls = generate_tango_walls(rectangle(30., thickness), params);

    REQUIRE(walls.walls.size() == loops);
    for (size_t depth = 1; depth < loops; ++depth)
        for (const Arachne::ExtrusionJunction &junction : walls.walls[depth].front().junctions)
            CHECK_THAT(unscaled(junction.w), WithinAbs(width, 0.006));
    CHECK_THAT(extruded_area(walls) / (30. * thickness), WithinAbs(1., 0.02));
}

TEST_CASE("Tango widens the outer walls only where that avoids gap fill", "[TangoWalls]")
{
    // The nominal walls take 1.6 and the inner walls may take 0.4 more. A strip of up to 0.6 would get gap fill.
    auto [thickness, outer_width] = GENERATE(table<double, double>({ { 1.95, 0.4 }, { 2.1, 0.462 }, { 2.17, 0.497 }, { 2.25, 0.4 } }));
    CAPTURE(thickness);
    TangoWallsParams params = tango_params(2);
    params.max_gap = scaled<coord_t>(0.6);
    const TangoWalls walls = generate_tango_walls(rectangle(30., thickness), params);

    REQUIRE(walls.walls.size() == 2);
    for (const Arachne::ExtrusionJunction &junction : walls.walls[0].front().junctions)
        CHECK_THAT(unscaled(junction.w), WithinAbs(outer_width, 0.006));
    const bool filled = thickness < 2.2;
    CHECK((area_mm2(walls.inner_area) + area_mm2(walls.gaps) < 0.01 * 30. * thickness) == filled);
}

TEST_CASE("Tango outer walls keep their width past the ribs of a thin part", "[TangoWalls]")
{
    // Two wide outer walls fill the plate, and an inner loop fits in the ribs. In the second one it does not reach the corners beside them.
    struct Plate { TangoWallsParams params; double thickness, half_rib, spacing; };
    const Plate plate = GENERATE(Plate{ default_params(), 1.018, 0.95, 4. }, Plate{ wide_nozzle_params(), 1.66, 1.25, 5. });
    CAPTURE(plate.thickness);
    Polygons parts{ box(0., 0., 40., plate.thickness) };
    for (const double x : { 20. - plate.spacing, 20., 20. + plate.spacing })
        parts.push_back(box(x - plate.half_rib, 0.5 * plate.thickness, x + plate.half_rib, plate.thickness + 2.));
    const TangoWalls walls = generate_tango_walls(union_ex(parts), plate.params);
    REQUIRE(walls.walls.size() == 2);
    CHECK_FALSE(walls.walls.back().empty());
    // The width at the ends of the plate may differ.
    const auto [least, most] = outer_widths(walls, 15., 25.);
    CHECK(least > coord_t(1.2 * double(plate.params.outer.nominal)));
    CHECK(double(most - least) < 0.05 * double(plate.params.outer.nominal));
}

TEST_CASE("Tango outer walls change their width at the ribs of a thin part unless they are to be steady", "[TangoWalls]")
{
    TangoWallsParams params = default_params();
    params.outer_wall_width = TangoOuterWallWidth::Adaptive;
    Polygons parts{ box(0., 0., 40., 1.018) };
    for (const double x : { 16., 20., 24. })
        parts.push_back(box(x - 0.95, 0.5, x + 0.95, 3.));
    const auto [least, most] = outer_widths(generate_tango_walls(union_ex(parts), params), 15., 25.);
    CHECK(double(most - least) > 0.2 * double(params.outer.nominal));
}

TEST_CASE("Fixed Tango outer walls are nominal wherever two of them fit", "[TangoWalls]")
{
    // From just enough room for two outer walls to room for the widest inner ones.
    TangoWallsParams params = default_params();
    params.outer_wall_width = TangoOuterWallWidth::Fixed;
    const size_t wall_count = GENERATE(1, 2, 3);
    CAPTURE(wall_count);
    params.wall_count = wall_count;
    const double     thinnest = 2. * unscaled(params.outer.nominal) + 0.02;
    const ExPolygons wedge{ ExPolygon(Polygon({ Point::new_scale(0., 0.), Point::new_scale(40., 0.), Point::new_scale(40., 3.5), Point::new_scale(0., thinnest) })) };
    const TangoWalls walls    = generate_tango_walls(wedge, params);
    const auto [least, most]  = outer_widths(walls, 0., 40.);
    CHECK(double(least) > 0.98 * double(params.outer.nominal));
    CHECK(double(most) < 1.02 * double(params.outer.nominal));
    CHECK((walls.walls.size() == 1) == (wall_count == 1));
}

TEST_CASE("Fixed Tango outer walls adapt where two of them do not fit", "[TangoWalls]")
{
    TangoWallsParams params = default_params();
    params.outer_wall_width = TangoOuterWallWidth::Fixed;
    // One wide line, and two narrow walls.
    const double share = GENERATE(1.4, 1.8);
    CAPTURE(share);
    const double     thickness = share * unscaled(params.outer.nominal);
    const TangoWalls walls     = generate_tango_walls(rectangle(30., thickness), params);
    REQUIRE(walls.walls.size() == 1);
    REQUIRE(walls.walls[0].size() == 1);
    const bool line = share < 1.5;
    CHECK(walls.walls[0].front().is_closed != line);
    const auto [least, most] = outer_widths(walls, -1., 31.);
    CHECK_THAT(unscaled(most), WithinAbs(line ? thickness : 0.5 * thickness, 0.01));
}

TEST_CASE("Tango inner walls run straight past the thin ribs beside fixed outer walls", "[TangoWalls]")
{
    // Two fixed outer walls leave a strip in the ribs, too thin for inner walls.
    TangoWallsParams params = default_params();
    params.outer_wall_width = TangoOuterWallWidth::Fixed;
    const double lean = GENERATE(0., 2.);
    CAPTURE(lean);
    Polygons parts{ box(0., 0., 40., 1.8) };
    for (const double x : { 16., 20., 24. })
        parts.push_back(Polygon({ Point::new_scale(x - 0.65, 1.), Point::new_scale(x + 0.65, 1.), Point::new_scale(x + 0.65 + lean, 5.), Point::new_scale(x - 0.65 + lean, 5.) }));
    const TangoWalls walls = generate_tango_walls(union_ex(parts), params);
    REQUIRE(walls.walls.size() == 2);
    REQUIRE(walls.walls.back().size() == 1);
    // As far apart as in a part without ribs.
    const TangoWalls plain  = generate_tango_walls(rectangle(40., 1.8), params);
    const auto       height = [](const TangoWalls &walls) { return unscaled(double(get_extents(walls.walls.back().front().toPolygon()).size().y())); };
    CHECK_THAT(height(walls), WithinAbs(height(plain), 0.01));
}

TEST_CASE("Tango outer walls keep their width past a wider place with inner walls", "[TangoWalls]")
{
    // The outer walls leave room for the inner ones on both sides of it.
    const TangoWallsParams params = wide_nozzle_params();
    const TangoWalls       walls  = generate_tango_walls(union_ex(Polygons{ box(0., 0., 40., 1.8), box(17., 0., 23., 1.98) }), params);
    REQUIRE(walls.walls.size() == 2);
    const auto [least, most] = outer_widths(walls, 5., 35.);
    CHECK(most < params.outer.nominal);
    CHECK(double(most - least) < 0.05 * double(params.outer.nominal));
}

TEST_CASE("Tango outer walls keep their width at a rib that would leave a tiny gap", "[TangoWalls]")
{
    // The outer walls close the plate and the ribs, but for a small triangle where they join.
    const TangoWallsParams params = wide_nozzle_params();
    Polygons               parts{ box(0., 0., 40., 1.5) };
    for (const double x : { 15., 20., 25. })
        parts.push_back(box(x - 0.8, 0.75, x + 0.8, 4.5));
    const ExPolygons part  = union_ex(parts);
    const TangoWalls walls = generate_tango_walls(part, params);
    const auto [least, most] = outer_widths(walls, 10., 30.);
    CHECK(least >= scaled<coord_t>(0.74));
    CHECK(most <= scaled<coord_t>(0.81));
    // At the ribs only, as the round lines leave the outer corners open too.
    const ExPolygons gaps = opening_ex(diff_ex(to_polygons(part), printed(walls)), scaled<float>(0.025));
    CHECK(area_mm2(intersection_ex(gaps, ExPolygons{ ExPolygon(box(10., 0.3, 30., 2.)) })) < 3. * 0.2 * 0.556 * 0.556);
}

TEST_CASE("Tango fills a rib a little too narrow at its base with one inner loop", "[TangoWalls]")
{
    // The outer walls of the plate stay wide around the ribs, which leaves just less than two inner walls of the minimum width there.
    Polygons parts{ box(0., 0., 40., 1.72) };
    for (const double x : { 15., 20., 25. })
        parts.push_back(Polygon({ Point::new_scale(x - 1.26, 0.8), Point::new_scale(x + 1.26, 0.8), Point::new_scale(x + 1.31, 4.7), Point::new_scale(x - 1.31, 4.7) }));
    const TangoWalls walls = generate_tango_walls(union_ex(parts), wide_nozzle_params());
    REQUIRE(walls.walls.size() == 2);
    CHECK(walls.walls.back().size() == 3);
}

TEST_CASE("Tango inner walls do not end in a part about as thick as they need", "[TangoWalls]")
{
    // They would start at 1.79 mm, in the middle of the plate, where the outer walls are the widest.
    const TangoWallsParams params = wide_nozzle_params();
    const TangoWalls       walls  = generate_tango_walls({ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(40., 0.), Point::new_scale(40., 1.81), Point::new_scale(0., 1.76) }) }, params);
    REQUIRE(walls.walls.size() == 2);
    REQUIRE(walls.walls.back().size() == 1);
    CHECK(unscaled(double(get_extents(walls.walls.back().front().toPolygon()).size().x())) > 38.);
    const auto [least, most] = outer_widths(walls, 5., 35.);
    CHECK(most < params.outer.nominal);
    CHECK(double(most - least) < 0.05 * double(params.outer.nominal));
}

TEST_CASE("Tango widens an outer wall generated on its own as it does with its inner walls", "[TangoWalls]")
{
    // Three strips where the outer walls shrink, stay and widen for the inner ones.
    const double thickness = GENERATE(1.3, 1.7, 2.3);
    CAPTURE(thickness);
    TangoWallsParams params = tango_params(2);
    params.max_gap = scaled<coord_t>(0.6);
    const TangoWalls together = generate_tango_walls(rectangle(30., thickness), params);
    params.wall_count  = 1;
    params.later_walls = 1;
    const TangoWalls alone = generate_tango_walls(rectangle(30., thickness), params);

    REQUIRE(together.walls.size() == 2);
    REQUIRE(alone.walls.size() == 1);
    REQUIRE(alone.walls[0].size() == together.walls[0].size());
    CHECK(alone.walls[0][0].junctions == together.walls[0][0].junctions);
}

TEST_CASE("Tango walls close a thin part up to where it joins another one", "[TangoWalls]")
{
    const double thickness = GENERATE(1.9, 2.1, 2.17);
    CAPTURE(thickness);
    // A wall standing on a wide base.
    const ExPolygons part{ ExPolygon({ Point::new_scale(-10., -8.), Point::new_scale(10., -8.), Point::new_scale(10., 0.),
                                       Point::new_scale(0.5 * thickness, 0.), Point::new_scale(0.5 * thickness, 12.),
                                       Point::new_scale(-0.5 * thickness, 12.), Point::new_scale(-0.5 * thickness, 0.), Point::new_scale(-10., 0.) }) };
    TangoWallsParams params = tango_params(2);
    params.max_gap = scaled<coord_t>(0.6);
    const TangoWalls walls = generate_tango_walls(part, params);

    // The inner walls turn into the base 0.8 below its top.
    const ExPolygons thin{ ExPolygon({ Point::new_scale(-1., -0.7), Point::new_scale(1., -0.7), Point::new_scale(1., 12.), Point::new_scale(-1., 12.) }) };
    CHECK(area_mm2(intersection_ex(walls.inner_area, thin)) < 0.01);
    CHECK(area_mm2(walls.gaps) < 0.05);
}

TEST_CASE("Tango walls change their width at the corner where a thin part ends", "[TangoWalls]")
{
    // A 2.1 thick wall on a wide base, upright and leaning by up to 45 degrees.
    const double lean = GENERATE(0., 4., -4., 7., 12., -12.);
    CAPTURE(lean);
    const double half = 0.5 * 2.1 * std::hypot(12., lean) / 12.;
    const ExPolygons part{ ExPolygon({ Point::new_scale(-10., -8.), Point::new_scale(10., -8.), Point::new_scale(10., 0.),
                                       Point::new_scale(half, 0.), Point::new_scale(half + lean, 12.),
                                       Point::new_scale(-half + lean, 12.), Point::new_scale(-half, 0.), Point::new_scale(-10., 0.) }) };
    TangoWallsParams params = tango_params(2);
    params.max_gap = scaled<coord_t>(0.6);
    const TangoWalls walls = generate_tango_walls(part, params);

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

TEST_CASE("Tango outer walls of two widths stay inside the part at their corner", "[TangoWalls]")
{
    // A bar as thick as two wide walls. The step at its end is short, so the wall along the end is narrow. It may lean.
    const double lean = GENERATE(0., 0.3, -0.3);
    CAPTURE(lean);
    const ExPolygons part{ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(8. - lean, 0.), Point::new_scale(8. + lean, 1.55),
                                       Point::new_scale(7.4 + lean, 1.55), Point::new_scale(7.4, 1.1), Point::new_scale(0., 1.1) }) };
    const TangoWalls walls = generate_tango_walls(part, tango_params(2));
    coord_t widest = 0, narrowest = scaled<coord_t>(1.);
    for_each_wall(walls, [&](const Arachne::ExtrusionLine &line) {
        for (const Arachne::ExtrusionJunction &junction : line.junctions) {
            widest    = std::max(widest, junction.w);
            narrowest = std::min(narrowest, junction.w);
        }
    });
    CHECK(widest - narrowest > scaled<coord_t>(0.15));
    // Leaning back, the step gets a line of its own.
    CHECK(area_mm2(intersection_ex(diff_ex(printed(walls), part), ExPolygons{ ExPolygon(box(0., -1., 9., 1.1)) })) < 0.005);
}

TEST_CASE("Tango leaves a gap that the width limits do not let it close", "[TangoWalls]")
{
    TangoWallsParams params = tango_params(2);
    params.outer = params.inner = { scaled<coord_t>(0.4), scaled<coord_t>(0.38), scaled<coord_t>(0.42) };
    const TangoWalls walls = generate_tango_walls(rectangle(30., 2.), params);

    for_each_wall(walls, [](const Arachne::ExtrusionLine &line) {
        for (const Arachne::ExtrusionJunction &junction : line.junctions) {
            CHECK(unscaled(junction.w) > 0.38 - 0.006);
            CHECK(unscaled(junction.w) < 0.42 + 0.006);
        }
    });
    CHECK(area_mm2(walls.inner_area) + area_mm2(walls.gaps) > 30. * 2. * 0.1);
}

TEST_CASE("Tango prints a part that one line can fill as a single line", "[TangoWalls]")
{
    const double thickness = GENERATE(0.3, 0.4, 0.5, 0.58);
    CAPTURE(thickness);
    const TangoWalls walls = generate_tango_walls(rectangle(30., thickness), tango_params(3));

    REQUIRE(walls.walls.size() == 1);
    REQUIRE(walls.walls.front().size() == 1);
    const Arachne::ExtrusionLine &line = walls.walls.front().front();
    CHECK_FALSE(line.is_closed);
    for (const Arachne::ExtrusionJunction &junction : line.junctions)
        CHECK_THAT(unscaled(junction.w), WithinAbs(thickness, 0.01));
    // Its round ends reach the ends of the part.
    CHECK_THAT(unscaled(double(line.getLength())), WithinAbs(30. - thickness, 0.05));
}

TEST_CASE("Tango prints thin strokes that meet without loops", "[TangoWalls]")
{
    // A letter T with strokes of 0.5, which are wider where they meet.
    const ExPolygons part{ ExPolygon({ Point::new_scale(-0.25, 0.), Point::new_scale(0.25, 0.), Point::new_scale(0.25, 4.), Point::new_scale(2., 4.),
                                       Point::new_scale(2., 4.5), Point::new_scale(-2., 4.5), Point::new_scale(-2., 4.), Point::new_scale(-0.25, 4.) }) };
    const TangoWalls walls = generate_tango_walls(part, tango_params(3));

    REQUIRE(walls.walls.size() == 1);
    CHECK(walls.walls.front().size() <= 3);
    for_each_wall(walls, [](const Arachne::ExtrusionLine &line) { CHECK_FALSE(line.is_closed); });
    CHECK_THAT(extruded_area(walls) / area_mm2(part), WithinAbs(1., 0.12));
}

TEST_CASE("Tango prints a line in a part too small for a loop", "[TangoWalls]")
{
    const ExPolygons part = GENERATE(rectangle(0.6, 0.45),
                                     ExPolygons{ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(0.7, 0.), Point::new_scale(0.35, 0.6) }) });
    const TangoWalls walls = generate_tango_walls(part, tango_params(3));

    REQUIRE(walls.walls.size() == 1);
    REQUIRE(walls.walls.front().size() == 1);
    CHECK_THAT(extruded_area(walls), WithinAbs(area_mm2(part), 0.02));
}

TEST_CASE("Tango joins a single line to the walls where a part gets wider", "[TangoWalls]")
{
    // A wedge with its tip at the origin.
    const double degrees = GENERATE(8., 14.);
    const double height  = 12. * std::tan(0.5 * degrees * PI / 180.);
    const TangoWalls walls = generate_tango_walls({ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(12., -height), Point::new_scale(12., height) }) }, tango_params(2));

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

TEST_CASE("Tango narrows a single line with the part", "[TangoWalls]")
{
    TangoWallsParams params = printer_params();
    params.outer.max = params.inner.max = GENERATE(597079, 657079);
    CAPTURE(params.outer.max);
    // A blade that grows from nothing to 5 mm. The exact points matter: the medial axis starts with a very short edge.
    const Point    tip(-39312945, 0), end(39978540, 2477859);
    const TangoWalls walls = generate_tango_walls({ ExPolygon({ end, tip, Point(end.x(), -end.y()) }) }, params);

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

TEST_CASE("Tango widens the walls in a sharp tip", "[TangoWalls]")
{
    const double degrees = GENERATE(18., 25.);
    const double height  = 12. * std::tan(0.5 * degrees * PI / 180.);
    const TangoWalls walls = generate_tango_walls({ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(12., -height), Point::new_scale(12., height) }) }, tango_params(2));

    REQUIRE(walls.walls.size() == 2);
    double widest = 0.;
    for (const Arachne::ExtrusionLine &line : walls.walls.back())
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            widest = std::max(widest, unscaled(junction.w));
    CHECK(widest > 0.5);
}

TEST_CASE("Tango outer walls stay nominal where a sharp tip gets wide enough for infill", "[TangoWalls]")
{
    const double degrees = GENERATE(20., 22., 28.);
    CAPTURE(degrees);
    const double   slope  = std::tan(0.5 * degrees * PI / 180.);
    TangoWallsParams params = printer_params();
    params.outer.max = params.inner.max = 597079;
    const TangoWalls walls = generate_tango_walls({ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(20., -20. * slope), Point::new_scale(20., 20. * slope) }) }, params);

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

// Two blocks joined by a small body between two necks that have room for one line only.
TEST_CASE("Tango prints the short lines at the ends of a small loop together with it", "[TangoWalls]")
{
    const double neck  = GENERATE(0.8, 1.0);
    const double block = 10.;
    const bool   both  = GENERATE(true, false);
    CAPTURE(neck, both);
    Polygons shape = { box(-3., -0.6, 3., 0.6), box(-3. - neck, -0.17, 0., 0.17), box(-3. - neck - block, -5., -3. - neck, 5.) };
    if (both)
        append(shape, Polygons{ box(0., -0.17, 3. + neck, 0.17), box(3. + neck, -5., 3. + neck + block, 5.) });
    const ExPolygons outline = union_ex(shape);
    REQUIRE(outline.size() == 1);
    TangoWallsParams params = default_params();
    params.wall_count  = 1;
    params.later_walls = 2;
    const TangoWalls walls = generate_tango_walls(outline, params);
    size_t closed = 0, open = 0;
    double min_x = 0., max_x = 0.;
    for_each_wall(walls, [&](const Arachne::ExtrusionLine &line) {
        if (line.is_closed) {
            // The walls of the blocks are too long to open.
            CHECK(unscaled(double(line.getLength())) > 30.);
            ++closed;
            return;
        }
        ++open;
        CHECK(unscaled(double(line.getLength())) > 5.);
        for (const Arachne::ExtrusionJunction &junction : line.junctions) {
            min_x = std::min(min_x, unscaled(junction.p.x()));
            max_x = std::max(max_x, unscaled(junction.p.x()));
        }
    });
    CHECK(closed == (both ? 2 : 1));
    CHECK(open == (both ? 2 : 1));
    // The lines still reach through the necks.
    CHECK(min_x < -3. - 0.5 * neck);
    CHECK((max_x > 3. + 0.5 * neck) == both);
}

// A stem with wider walls than its foot, which a neck joins to a block.
TEST_CASE("Tango keeps the widths of a small loop that opens for a short line", "[TangoWalls]")
{
    const double foot = GENERATE(0.9, 1.);
    CAPTURE(foot);
    const ExPolygons outline = union_ex(Polygons{ box(-0.6, -0.1, 0.6, 6.), box(-1.5, -foot, 1.5, 0.), box(-2.4, -0.5 * foot - 0.17, 0., -0.5 * foot + 0.17), box(-12.4, -5., -2.4, 5.) });
    REQUIRE(outline.size() == 1);
    TangoWallsParams params = default_params();
    params.wall_count  = 1;
    params.later_walls = 2;
    size_t open = 0;
    for_each_wall(generate_tango_walls(outline, params), [&](const Arachne::ExtrusionLine &line) {
        if (line.is_closed)
            return;
        ++open;
        CHECK(unscaled(double(line.getLength())) > 10.);
        // The width changes at the corners only.
        for (size_t i = 1; i < line.junctions.size(); ++i) {
            const Arachne::ExtrusionJunction &a = line.junctions[i - 1], &b = line.junctions[i];
            if (unscaled((b.p - a.p).cast<double>().norm()) > 1.)
                CHECK(std::abs(unscaled(a.w) - unscaled(b.w)) < 0.01);
        }
    });
    CHECK(open == 1);
}

// The stem of a letter with its serifs, which are closer together than the length of a short line.
TEST_CASE("Tango prints the foot of a letter as one line", "[TangoWalls]")
{
    // With a point, the loop of the stem starts between the serifs.
    const double point = GENERATE(0., 0.08);
    CAPTURE(point);
    const Polygon letter = Polygon::new_scale(Pointfs{ { -1.05, 0. }, { -0.4, 0. }, { 0., -point }, { 0.4, 0. }, { 1.05, 0. }, { 1.05, 0.34 }, { 0.4, 0.34 }, { 0.4, 6. }, { -0.4, 6. }, { -0.4, 0.34 }, { -1.05, 0.34 } });
    TangoWallsParams params = default_params();
    params.wall_count  = 1;
    params.later_walls = 2;
    std::vector<double> lengths, spans;
    for_each_wall(generate_tango_walls({ ExPolygon(letter) }, params), [&](const Arachne::ExtrusionLine &line) {
        CHECK(! line.is_closed);
        lengths.emplace_back(unscaled(double(line.getLength())));
        spans.emplace_back(unscaled((line.junctions.back().p - line.junctions.front().p).cast<double>().norm()));
    });
    REQUIRE(lengths.size() == 2);
    const size_t foot = lengths[0] < lengths[1] ? 0 : 1;
    CHECK(lengths[foot] > 1.5);
    CHECK(spans[foot] > 1.5);
    CHECK(lengths[1 - foot] > 10.);
}

// A short line whose nearest loop is on the other side of a notch.
TEST_CASE("Tango joins no short line to a loop across the outside of the part", "[TangoWalls]")
{
    const ExPolygons outline = union_ex(Polygons{ Polygon::new_scale(Pointfs{ { -0.8, 1.4 }, { -1.43, 0.38 }, { -1.22, 1.03 }, { -1.83, 0.5 }, { -0.86, -0.04 }, { 0.29, -2.23 } }) });
    REQUIRE(outline.size() == 1);
    TangoWallsParams params = default_params();
    params.wall_count = 1;
    size_t walls = 0;
    for_each_wall(generate_tango_walls(outline, params), [&](const Arachne::ExtrusionLine &line) {
        ++walls;
        Polyline path;
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            path.points.emplace_back(junction.p);
        CHECK(diff_pl(Polylines{ path }, offset_ex(outline, scaled<float>(0.01))).empty());
    });
    CHECK(walls == 3);
}

// The pupil of a relief, 1.2mm wide with a concave side and a sharp corner across from it. Few points of that side see only the blunt end of the corner.
TEST_CASE("Tango gives a small part with a sharp corner across from its longest side one even loop", "[TangoWalls]")
{
    const std::vector<Vec2d> pupil = {
        { -0.551, -0.683 }, { -0.622, -0.785 }, { -0.728, -0.907 }, { -0.819, -0.989 }, { -0.828, -1.005 }, { -0.826, -1.024 }, { -0.810, -1.036 },
        { -0.607, -0.987 }, { -0.289, -0.868 }, { 0.025, -0.712 }, { 0.322, -0.523 }, { 0.609, -0.294 }, { 0.865, -0.040 }, { 0.868, -0.015 },
        { 0.788, 0.151 }, { 0.637, 0.327 }, { 0.431, 0.493 }, { 0.182, 0.641 }, { -0.121, 0.778 }, { -0.451, 0.888 }, { -0.779, 0.963 },
        { -0.802, 0.958 }, { -0.812, 0.942 }, { -0.808, 0.921 }, { -0.700, 0.818 }, { -0.621, 0.725 }, { -0.532, 0.590 }, { -0.476, 0.482 },
        { -0.419, 0.330 }, { -0.389, 0.212 }, { -0.371, 0.092 }, { -0.365, -0.030 }, { -0.376, -0.192 }, { -0.398, -0.312 }, { -0.431, -0.429 },
        { -0.493, -0.579 }
    };
    const double angle  = GENERATE(0., 37., 90., 180.);
    const bool   mirror = GENERATE(false, true);
    CAPTURE(angle, mirror);
    Polygon outline;
    for (const Vec2d &point : pupil)
        outline.points.push_back(Point::new_scale(mirror ? -point.x() : point.x(), point.y()));
    outline.rotate(Geometry::deg2rad(angle));
    outline.make_counter_clockwise();
    const TangoWalls walls = generate_tango_walls(offset_ex(ExPolygon(outline), -scaled<float>(0.02)), default_params());
    size_t  count  = 0;
    coord_t widest = 0;
    for_each_wall(walls, [&count, &widest](const Arachne::ExtrusionLine &line) {
        ++count;
        CHECK(line.is_closed);
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            widest = std::max(widest, junction.w);
    });
    CHECK(count == 1);
    CHECK(unscaled(widest) < 0.52);
    CHECK(area_mm2(walls.gaps) + area_mm2(walls.inner_area) < 0.02);
}

TEST_CASE("Tango gives the end of a sharp tip a line only where it is long", "[TangoWalls]")
{
    auto [default_limits, degrees, lines] = GENERATE(table<bool, double, size_t>({ { false, 10., 2 }, { false, 20., 1 }, { false, 22., 1 }, { false, 28., 1 },
        { true, 17., 2 }, { true, 20., 1 }, { true, 28., 1 } }));
    CAPTURE(default_limits, degrees);
    const double   height = 12. * std::tan(0.5 * degrees * PI / 180.);
    const TangoWalls walls  = generate_tango_walls({ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(12., -height), Point::new_scale(12., height) }) },
                                            default_limits ? default_params() : printer_params());

    REQUIRE(! walls.walls.empty());
    CHECK(walls.walls[0].size() == lines);
}

TEST_CASE("Tango walls keep their width opposite a junction and around a bend", "[TangoWalls]")
{
    // Walls of 2.0 that meet as a T and as an L.
    const bool       bend = GENERATE(false, true);
    const ExPolygons part = bend ?
        ExPolygons{ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(12., 0.), Point::new_scale(12., 2.), Point::new_scale(2., 2.),
                                Point::new_scale(2., 12.), Point::new_scale(0., 12.) }) } :
        ExPolygons{ ExPolygon({ Point::new_scale(-12., 0.), Point::new_scale(12., 0.), Point::new_scale(12., 2.), Point::new_scale(1., 2.),
                                Point::new_scale(1., 12.), Point::new_scale(-1., 12.), Point::new_scale(-1., 2.), Point::new_scale(-12., 2.) }) };
    CAPTURE(bend);
    TangoWallsParams params = tango_params(2);
    params.max_gap = scaled<coord_t>(0.6);
    const TangoWalls walls = generate_tango_walls(part, params);

    CHECK(area_mm2(walls.gaps) + area_mm2(walls.inner_area) < 0.05);
    // The inner walls on the straight side.
    for (const Arachne::ExtrusionLine &line : walls.walls.back())
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            if (unscaled(junction.p.y()) < 0.9)
                CHECK_THAT(unscaled(junction.w), WithinAbs(0.6, 0.02));
}

TEST_CASE("Tango inner walls go on through a joint with a part that has none", "[TangoWalls]")
{
    // Three struts, one a little too thin for the inner walls.
    const ExPolygons part = union_ex(Polygons{
        Polygon({ Point::new_scale(-0.58, 0.), Point::new_scale(0.58, 0.), Point::new_scale(0.58, 12.), Point::new_scale(-0.58, 12.) }),
        Polygon({ Point::new_scale(0.33, -0.56), Point::new_scale(10.72, -6.56), Point::new_scale(11.35, -5.46), Point::new_scale(0.33, 0.9) }),
        Polygon({ Point::new_scale(-0.33, 0.9), Point::new_scale(-11.35, -5.46), Point::new_scale(-10.72, -6.56), Point::new_scale(0., -0.37), Point::new_scale(0.4, -0.6), Point::new_scale(0.4, 0.9) }) });
    REQUIRE(part.size() == 1);
    const TangoWalls walls = generate_tango_walls(part, tango_params(2));

    REQUIRE(walls.walls.size() == 2);
    CHECK(walls.walls.back().size() == 1);
    CHECK(area_mm2(walls.gaps) < 0.1);
}

TEST_CASE("Tango walls at a joint do not depend on a hole elsewhere in the part", "[TangoWalls]")
{
    const Point   joint   = Point::new_scale(2.1, 0.5);
    const Polygon contour({ Point::new_scale(0., 0.), Point::new_scale(-8., 0.), Point::new_scale(-8., -10.), Point::new_scale(12., -10.),
                            Point::new_scale(3.7905, -3.1252), joint, Point::new_scale(2.1, 7.), Point::new_scale(0., 7.) });
    const auto widths_at_joint = [&contour, &joint](double hole_x) {
        Polygon hole = box(hole_x, -8., hole_x + 1.5, -6.5);
        hole.reverse();
        const TangoWalls walls = generate_tango_walls({ ExPolygon(contour, hole) }, default_params());
        REQUIRE_FALSE(walls.walls.empty());
        std::vector<coord_t> widths;
        for (const Arachne::ExtrusionJunction &junction : walls.walls.front().front().junctions)
            if ((junction.p - joint).cast<double>().norm() < scaled<double>(2.))
                widths.push_back(junction.w);
        std::sort(widths.begin(), widths.end());
        return widths;
    };
    const std::vector<coord_t> widths = widths_at_joint(-6.);
    REQUIRE_FALSE(widths.empty());
    CHECK(widths_at_joint(1.) == widths);
}

TEST_CASE("Tango walls are nominal along a side past the joint with a thin part", "[TangoWalls]")
{
    // 0.22mm lines of a 0.2mm nozzle. A 0.6mm thick arm leaves the larger part at the last corner but two.
    TangoWallsParams params;
    params.outer                = { 198540, 128540, 298540 };
    params.inner                = params.outer;
    params.wall_count           = 2;
    params.outer_wall_clearance = 10730;
    params.min_feature          = 45207;
    params.min_step             = 66667;
    params.narrow_infill        = 397080;
    params.max_gap              = 298540;
    const Point         corner  = Point::new_scale(0.4696, 0.3866);
    const Point         end     = Point::new_scale(20.9484, -13.9528);
    const TangoWalls walls   = generate_tango_walls({ ExPolygon(Polygon({ Point::new_scale(0., 0.), Point::new_scale(-5.1962, -3.), Point::new_scale(6.0827, -22.5355),
        end, corner, Point::new_scale(-3.4804, 7.2282), Point::new_scale(-4., 6.9282) })) }, params);

    REQUIRE_FALSE(walls.walls.empty());
    const Line side(corner, end);
    double     nominal = 0., other = 0.;
    const std::vector<Arachne::ExtrusionJunction> &junctions = walls.walls.front().front().junctions;
    for (size_t i = 1; i < junctions.size(); ++i)
        if (const Point middle = (junctions[i - 1].p + junctions[i].p) / 2; side.distance_to(middle) < scaled<double>(0.2))
            (std::max(std::abs(junctions[i - 1].w - params.outer.nominal), std::abs(junctions[i].w - params.outer.nominal)) < scaled<coord_t>(0.01) ? nominal : other) +=
                unscaled((junctions[i].p - junctions[i - 1].p).cast<double>().norm());
    CHECK(nominal > 20.);
    CHECK(other < 3.);
}

TEST_CASE("Tango spreads what does not fit over the innermost walls", "[TangoWalls]")
{
    // Room for 21.6 lines on each side of the middle.
    const ExPolygons    part  = rectangle(40., 17.3);
    const TangoWalls walls = generate_tango_walls(part, tango_params(999));
    REQUIRE(walls.walls.size() > 11);
    for (size_t depth = 0; depth < 11; ++depth)
        for (const Arachne::ExtrusionLine &line : walls.walls[depth])
            for (const Arachne::ExtrusionJunction &junction : line.junctions)
                CHECK(junction.w == scaled<coord_t>(0.4));
    CHECK(area_mm2(walls.inner_area) < 0.1);
    CHECK(area_mm2(walls.gaps) < 0.1);
    CHECK_THAT(extruded_area(walls), WithinRel(area_mm2(part), 0.01));
}

TEST_CASE("Tango walls stay parallel to a side past the joint with a thin strut", "[TangoWalls]")
{
    const Polygon outside({ Point::new_scale(-23.4, -18.99), Point::new_scale(0., -18.99), Point::new_scale(0., -5.), Point::new_scale(-23.4, -5.) });
    // The holes beside the strut.
    const Polygons holes{
        Polygon({ Point::new_scale(-20.665, -6.54), Point::new_scale(-20.442, -6.427), Point::new_scale(-16.773, -7.22), Point::new_scale(-11.348, -13.482),
                  Point::new_scale(-13.663, -17.031), Point::new_scale(-21.732, -17.031) }),
        Polygon({ Point::new_scale(-10.2, -13.967), Point::new_scale(-6.154, -12.443), Point::new_scale(-1.396, -16.309), Point::new_scale(-1.319, -17.031),
                  Point::new_scale(-12.199, -17.031) }) };
    const TangoWalls walls = generate_tango_walls(diff_ex(Polygons{ outside }, holes), printer_params());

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

TEST_CASE("Tango walls that just fill a strut stay wide up to its end", "[TangoWalls]")
{
    // The strut leans, so the walls at its end face a corner. Two walls can fill 1.19416.
    const double thickness = GENERATE(1.1926, 1.1932, 1.1938);
    const auto   side      = [thickness](double y, double sign) {
        const double lean = 80.4 * PI / 180.;
        return Point::new_scale(-7. - (y - 17.) / std::tan(lean) + sign * 0.5 * thickness / std::sin(lean), y);
    };
    CAPTURE(thickness);
    const Polygon  outside({ Point::new_scale(-14., 6.), Point::new_scale(2.4, 6.), Point::new_scale(2.4, 18.957), Point::new_scale(-14., 18.957) });
    const Polygons holes{ Polygon({ Point::new_scale(-12., 17.), side(17., -1.), side(9., -1.), Point::new_scale(-12., 9.) }),
                          Polygon({ side(17., 1.), Point::new_scale(0.4, 17.), Point::new_scale(0.4, 9.), side(9., 1.) }) };
    const TangoWalls walls = generate_tango_walls(diff_ex(Polygons{ outside }, holes), default_params());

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
            CHECK(unscaled(a.w) + (unscaled(b.w) - unscaled(a.w)) * (y - ay) / (by - ay) > 0.58);
        }
    CHECK(crossed == 2);
}

TEST_CASE("Tango walls keep their full width up to the joint with a thinner part", "[TangoWalls]")
{
    // Two inner walls fill the bar with 0.55 each and the strut with 0.3 each.
    const Polygon bar({ Point::new_scale(0., 0.), Point::new_scale(30., 0.), Point::new_scale(30., 1.9), Point::new_scale(0., 1.9) });
    const Polygon strut({ Point::new_scale(14.3, -10.), Point::new_scale(15.7, -10.), Point::new_scale(15.7, 1.), Point::new_scale(14.3, 1.) });
    const TangoWalls walls = generate_tango_walls(union_ex(Polygons{ bar, strut }), tango_params(2));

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

TEST_CASE("Tango walls widen in the pockets of a crossing without splitting", "[TangoWalls]")
{
    // At 45 degrees the walls are too thin in the middle to widen.
    auto [degrees, thickness, filled] = GENERATE(table<double, double, bool>({ { 30., 1.3, true }, { 45., 1.2, false } }));
    CAPTURE(degrees);
    Polygon bar({ Point::new_scale(-8., -0.5 * thickness), Point::new_scale(8., -0.5 * thickness), Point::new_scale(8., 0.5 * thickness), Point::new_scale(-8., 0.5 * thickness) });
    Polygon other = bar;
    other.rotate(degrees * PI / 180.);
    TangoWallsParams params = printer_params();
    params.outer.max = params.inner.max = 597079;
    const TangoWalls walls = generate_tango_walls(union_ex(Polygons{ bar, other }), params);

    REQUIRE(walls.walls.size() == 2);
    CHECK(walls.walls[0].size() == 1);
    CHECK(walls.walls[1].size() == 1);
    if (filled)
        CHECK(area_mm2(walls.inner_area) < 0.1);
}

TEST_CASE("Tango walls agree in a joint just too wide for them, whatever its direction", "[TangoWalls]")
{
    // The ends of a snowflake's arms. Unless all the sides of a joint widen, or none, a small loop is left in it.
    const double degrees = GENERATE(0., 17., 30., 60.);
    CAPTURE(degrees);
    const auto arm = [](double x, double length, double thickness, double angle) {
        Polygon out = box(0., -0.5 * thickness, length, 0.5 * thickness);
        out.rotate(angle * PI / 180.);
        out.translate(Point::new_scale(x, 0.));
        return out;
    };
    Polygons shape;
    for (const double turn : { 0., 180. })
        for (Polygon part : { arm(0., 19.97854, 1.857078, 0.), arm(14., 4.478, 1.50706, 60.), arm(14., 4.478, 1.50706, -60.), arm(9.6, 6., 1.2, 60.), arm(9.6, 6., 1.2, -60.) }) {
            part.rotate((turn + degrees) * PI / 180.);
            shape.push_back(std::move(part));
        }
    TangoWallsParams params = default_params();
    params.wall_count = 3;
    CHECK(wall_count(generate_tango_walls(union_ex(shape), params)) == 2);
}

TEST_CASE("Tango gives a knob at the end of a thin part no loop of its own", "[TangoWalls]")
{
    // The widest outer walls close 1.2. The loop would be tiny in a knob that is a little wider, and is worth it in a longer end.
    const double thickness = GENERATE(1.2, 1.25, 1.3, 1.35);
    const double length    = GENERATE(0., 8.);
    CAPTURE(thickness, length);
    Polygons shape{ box(-10., -0.465, 0., 0.465), circle(Vec2d(0., 0.), 0.5 * thickness, 24) };
    if (length > 0.)
        shape.push_back(box(0., -0.7, length, 0.7));
    CHECK(wall_count(generate_tango_walls(union_ex(shape), default_params())) == (length > 0. ? 2 : 1));
}

TEST_CASE("Tango cuts the wall at a sharp corner only where the other walls fill the space", "[TangoWalls]")
{
    auto [degrees, thickness, cut] = GENERATE(table<double, double, bool>({ { 60., 1.3, true }, { 45., 1.6, false } }));
    CAPTURE(degrees);
    Polygon bar({ Point::new_scale(-8., -0.5 * thickness), Point::new_scale(8., -0.5 * thickness), Point::new_scale(8., 0.5 * thickness), Point::new_scale(-8., 0.5 * thickness) });
    Polygon other = bar;
    other.rotate(degrees * PI / 180.);
    TangoWallsParams params = printer_params();
    params.outer.max = params.inner.max = 597079;
    const TangoWalls walls = generate_tango_walls(union_ex(Polygons{ bar, other }), params);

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

TEST_CASE("Tango walls stay at the maximum width where they leave only a slit", "[TangoWalls]")
{
    // Two walls can fill 1.2.
    const auto [thickness, width] = GENERATE(table<double, double>({ { 1.24, 0.6 }, { 1.32, 0.4 } }));
    CAPTURE(thickness);
    size_t along_middle = 0;
    for_each_wall(generate_tango_walls(rectangle(30., thickness), tango_params(1)), [&along_middle, width = width](const Arachne::ExtrusionLine &line) {
        for (size_t i = 1; i < line.junctions.size(); ++i) {
            const Arachne::ExtrusionJunction &a = line.junctions[i - 1], &b = line.junctions[i];
            if ((unscaled(a.p.x()) > 15.) == (unscaled(b.p.x()) > 15.))
                continue;
            ++along_middle;
            CHECK_THAT(unscaled(a.w), WithinAbs(width, 0.006));
            CHECK_THAT(unscaled(b.w), WithinAbs(width, 0.006));
        }
    });
    CHECK(along_middle == 2);
}

TEST_CASE("Tango keeps a single line inside the part where its ends face each other", "[TangoWalls]")
{
    // A letter C with a stroke of 0.5 and an opening smaller than that.
    const double opening  = GENERATE(0.2, 0.4);
    const bool   mirrored = GENERATE(false, true);
    CAPTURE(opening, mirrored);
    const double sign = mirrored ? -1. : 1.;
    Polygon      letter;
    for (const Vec2d &point : { Vec2d(2., 0.5 * opening), Vec2d(2., 2.), Vec2d(-2., 2.), Vec2d(-2., -2.), Vec2d(2., -2.), Vec2d(2., -0.5 * opening),
                                Vec2d(1.5, -0.5 * opening), Vec2d(1.5, -1.5), Vec2d(-1.5, -1.5), Vec2d(-1.5, 1.5), Vec2d(1.5, 1.5), Vec2d(1.5, 0.5 * opening) })
        letter.points.push_back(Point::new_scale(sign * point.x(), point.y()));
    const ExPolygons part  = union_ex(Polygons{ letter });
    const TangoWalls   walls = generate_tango_walls(part, printer_params());

    CHECK(length_outside(walls, part) < 0.01);
    CHECK_THAT(extruded_area(walls) / area_mm2(part), WithinAbs(1., 0.06));
}

TEST_CASE("Tango prints the whole length of every stroke of a letter", "[TangoWalls]")
{
    // A letter I with thinner serifs on both sides of its ends. A single line leaves only its corners open, 0.07 of a serif of 0.8.
    auto [wide_nozzle, stem, serif] = GENERATE(table<bool, double, double>({ { false, 0.7, 0.25 }, { false, 0.7, 0.3 },
        { true, 1., 0.4 }, { true, 1., 0.8 }, { true, 1.2, 0.6 }, { true, 1.6, 0.6 } }));
    CAPTURE(wide_nozzle, stem, serif);
    const double     reach = wide_nozzle ? 2. : 1.2, height = wide_nozzle ? 12. : 5.;
    const ExPolygons part  = union_ex(Polygons{ box(-0.5 * stem, 0., 0.5 * stem, height), box(-reach, 0., reach, serif), box(-reach, height - serif, reach, height) });
    const TangoWalls   walls = generate_tango_walls(part, wide_nozzle ? wide_nozzle_params() : printer_params());

    CHECK(length_outside(walls, part) < 0.01);
    CHECK(open_area(walls, part) < 0.3);
}

TEST_CASE("Tango prints a pin of any shape with its own area", "[TangoWalls]")
{
    const int    corners = GENERATE(3, 6, 40);
    const double size    = GENERATE(0.45, 0.55, 0.65, 1.);
    CAPTURE(corners, size);
    Polygon pin;
    for (int i = 0; i < corners; ++i)
        pin.points.push_back(Point::new_scale(0.5 * size * std::cos(2. * PI * i / corners), 0.5 * size * std::sin(2. * PI * i / corners)));
    const ExPolygons part{ ExPolygon(pin) };
    const TangoWalls   walls = generate_tango_walls(part, printer_params());

    CHECK(length_outside(walls, part) < 0.01);
    CHECK_THAT(extruded_area(walls) / area_mm2(part), WithinAbs(1., 0.1));
}

TEST_CASE("Tango ends a line in a part thinner than the line inside it", "[TangoWalls]")
{
    // The narrowest line is 0.24mm wide.
    const double     thickness = GENERATE(0.15, 0.2);
    const Polygon    fin   = box(0., 5. - 0.5 * thickness, 2., 5. + 0.5 * thickness);
    const ExPolygons part  = GENERATE_COPY(ExPolygons{ ExPolygon(fin) }, union_ex(Polygons{ fin, box(1.9, 0., 12., 10.) }));
    CAPTURE(thickness, part.front().contour.size());
    const BoundingBox extent = get_extents(printed(generate_tango_walls(part, tango_params(2))));

    CHECK_THAT(unscaled(extent.min.x()), WithinAbs(0., 0.01));
    CHECK(unscaled(extent.max.x()) < (part.front().contour.size() == 4 ? 2.01 : 12.01));
}

TEST_CASE("Tango does not shorten a line that ends where the part gets too thin", "[TangoWalls]")
{
    // The narrowest printed thickness is 0.13mm, which the wedge has 1.56mm from its wide end.
    const ExPolygons part{ ExPolygon({ Point::new_scale(0., 0.), Point::new_scale(4., 0.09), Point::new_scale(4., 0.11), Point::new_scale(0., 0.2) }) };
    const TangoWalls   walls = generate_tango_walls(part, tango_params(2));

    CHECK_THAT(unscaled(get_extents(printed(walls)).max.x()), WithinAbs(1.56 + 0.12, 0.01));
}

TEST_CASE("Tango spreads the line of a short pin to all sides", "[TangoWalls]")
{
    const double length = GENERATE(0.45, 0.55, 0.7);
    CAPTURE(length);
    const ExPolygons  part   = rectangle(length, 0.45);
    const TangoWalls    walls  = generate_tango_walls(part, tango_params(2));
    const BoundingBox extent = get_extents(printed(walls));

    CHECK_THAT(extruded_area(walls), WithinAbs(area_mm2(part), 0.01));
    CHECK(unscaled(extent.min.x()) > -0.06);
    CHECK(unscaled(extent.max.x()) < length + 0.06);
    CHECK(unscaled(extent.min.y()) > -0.06);
    CHECK(unscaled(extent.max.y()) < 0.45 + 0.06);
}

TEST_CASE("Tango prints a shallow tab on a thin bar", "[TangoWalls]")
{
    const double thickness = GENERATE(0.9, 1.1, 1.3);
    CAPTURE(thickness);
    const Polygon    tab   = box(18.3, thickness - 0.01, 19., thickness + 0.3);
    const ExPolygons part  = union_ex(Polygons{ box(0., 0., 20., thickness), tab });
    const TangoWalls   walls = generate_tango_walls(part, printer_params());

    CHECK(open_area(walls, part) < 0.75 * unscaled(unscaled(tab.area())));
}

TEST_CASE("Tango walls go around a step too short for a loop", "[TangoWalls]")
{
    const double thickness = GENERATE(1.8, 3., 6.);
    CAPTURE(thickness);
    const ExPolygons part  = union_ex(Polygons{ box(0., 0., 20., thickness), box(8., thickness - 0.01, 8.6, thickness + 0.25) });
    const TangoWalls   walls = generate_tango_walls(part, default_params());

    for_each_wall(walls, [](const Arachne::ExtrusionLine &line) { CHECK(line.is_closed); });
    // Up to the edge of the step.
    CHECK(area_mm2(diff_ex(Polygons{ box(8.2, thickness, 8.4, thickness + 0.24) }, printed(walls))) < 0.001);
}

TEST_CASE("Tango leaves out a step shallower than the thinnest part", "[TangoWalls]")
{
    const auto [depth, lines] = GENERATE(table<double, int>({ { 0.11, 0 }, { 0.17, 1 } }));
    CAPTURE(depth);
    const ExPolygons part = union_ex(Polygons{ box(0., 0., 20., 5.), box(8., 4.99, 8.37, 5. + depth) });
    int              open = 0;
    for_each_wall(generate_tango_walls(part, default_params()), [&open](const Arachne::ExtrusionLine &line) { open += ! line.is_closed; });
    CHECK(open == lines);
}

// A long tip gets a line of its own.
TEST_CASE("Tango prints no stub at a sharp tip, however thin a part it prints", "[TangoWalls]")
{
    const double min_feature = GENERATE(0.03, 0.09, 0.157);
    const double half_tip    = GENERATE(1., 1.5, 2., 3.);
    CAPTURE(min_feature, half_tip);
    TangoWallsParams params = default_params();
    params.min_feature = scaled<coord_t>(min_feature);
    const ExPolygons part{ ExPolygon({ Point::new_scale(0., -half_tip), Point::new_scale(12., 0.), Point::new_scale(0., half_tip) }) };
    for_each_wall(generate_tango_walls(part, params), [](const Arachne::ExtrusionLine &line) { CHECK((line.is_closed || unscaled(double(line.getLength())) > 1.2)); });
}

TEST_CASE("Tango prints a stub that leaves a stem at an angle", "[TangoWalls]")
{
    const double stem = GENERATE(0.6, 0.8, 1.);
    CAPTURE(stem);
    Polygon stub = box(0., -0.25, 1., 0.25);
    stub.rotate(40. * PI / 180.);
    stub.translate(Point::new_scale(-0.4, 3.));
    const ExPolygons part = union_ex(Polygons{ box(-stem, 0., 0., 6.), stub });

    CHECK(open_area(generate_tango_walls(part, default_params()), part) < 0.15);
}

TEST_CASE("Tango prints the end of a stroke beyond a sharp hook", "[TangoWalls]")
{
    // Where the strokes meet, the part is thicker than two lines of the maximum width are wide.
    Polygon stroke = box(-0.4, 0., 0.4, 1.5);
    stroke.rotate(220. * PI / 180.);
    stroke.translate(Point::new_scale(0., 3.4));
    const ExPolygons part = union_ex(Polygons{ box(-0.25, 0., 0.25, 4.), stroke });

    CHECK(open_area(generate_tango_walls(part, default_params()), part) < 0.6);
}

TEST_CASE("Tango leads a single line straight to the walls at both of its ends", "[TangoWalls]")
{
    // A thin web between two blocks with slanted shoulders.
    const double thickness = GENERATE(0.35, 0.5);
    const double degrees   = GENERATE(30., 45., 60.);
    CAPTURE(thickness, degrees);
    const double half = 0.5 * thickness, run = 3. / std::tan(degrees * PI / 180.);
    Polygon      upper;
    for (const Vec2d &point : { Vec2d(9. + run, 0.), Vec2d(9. + run, half + 3.), Vec2d(3. + run, half + 3.), Vec2d(3., half),
                                Vec2d(-3., half), Vec2d(-3. - run, half + 3.), Vec2d(-9. - run, half + 3.), Vec2d(-9. - run, 0.) })
        upper.points.push_back(Point::new_scale(point.x(), point.y()));
    Polygon lower = upper;
    lower.rotate(PI);
    const TangoWalls walls = generate_tango_walls(union_ex(Polygons{ upper, lower }), printer_params());

    size_t lines = 0;
    for (const Arachne::ExtrusionLine &line : walls.walls.front())
        if (! line.is_closed) {
            ++lines;
            for (const Arachne::ExtrusionJunction &junction : line.junctions)
                CHECK_THAT(unscaled(junction.p.y()), WithinAbs(0., 0.02));
        }
    CHECK(lines == 1);
    CHECK(open_area(walls, { ExPolygon(box(-3., -half, 3., half)) }) < 0.08);
}

TEST_CASE("Tango lines around an eyelet end in the middle of the walls beside it", "[TangoWalls]")
{
    // A ring that one line fills, between two bars that get walls.
    const double ring = GENERATE(0.45, 0.5), bar = GENERATE(0.75, 1.);
    CAPTURE(ring, bar);
    const ExPolygons part  = diff_ex(Polygons{ circle({ 0., 0. }, 0.6 + ring), box(-8., -0.5 * bar, 8., 0.5 * bar) }, Polygons{ circle({ 0., 0. }, 0.6) });
    const TangoWalls   walls = generate_tango_walls(part, printer_params());

    CHECK(open_area(walls, part) < 0.06);
    CHECK(area_mm2(diff_ex(printed(walls), part)) < 0.1);
}

TEST_CASE("Tango fills the bridge between a hole and an edge", "[TangoWalls]")
{
    const double radius = GENERATE(2., 4.);
    const double bridge = GENERATE(range(0.4, 1.05, 0.1));
    CAPTURE(radius, bridge);
    const ExPolygons part  = diff_ex(Polygons{ box(-10., 0., 10., 14.) }, Polygons{ circle({ 0., radius + bridge }, radius) });
    const TangoWalls   walls = generate_tango_walls(part, wide_nozzle_params());

    CHECK(open_area(walls, { ExPolygon(box(-0.3, 0., 0.3, bridge)) }) < 0.06);
    // A line in a strip thinner than the minimum width reaches out of it a little.
    CHECK(area_mm2(diff_ex(printed(walls), offset_ex(part, scaled<float>(0.02)))) < 0.07);
}

TEST_CASE("Tango walls end with a sharp corner that they cut short", "[TangoWalls]")
{
    // A blade with a blunt end, on a thin strut.
    const double degrees = GENERATE(10., 12., 15.);
    CAPTURE(degrees);
    const double     half  = 0.25 + 4. * std::tan(degrees * PI / 180.);
    const ExPolygons part  = union_ex(Polygons{ box(-4., -0.2, 0.01, 0.2),
        Polygon({ Point::new_scale(0., -half), Point::new_scale(4., -0.25), Point::new_scale(4., 0.25), Point::new_scale(0., half) }) });
    const TangoWalls   walls = generate_tango_walls(part, printer_params());

    CHECK(length_outside(walls, part) < 0.01);
}

TEST_CASE("Tango leaves room for gap fill where the inner walls of a larger nozzle do not fit", "[TangoWalls]")
{
    const TangoWallsParams params    = two_nozzle_params();
    const double         thickness = GENERATE(range(1.2, 1.95, 0.1));
    CAPTURE(thickness);
    const ExPolygons part  = rectangle(20., thickness);
    const TangoWalls   walls = generate_tango_walls(part, params);

    CHECK(open_area(walls, part) < 0.1);
    // No strip narrower than the narrowest line.
    CHECK_THAT(area_mm2(opening_ex(walls.gaps, 0.49f * float(params.inner.min))), WithinAbs(area_mm2(walls.gaps), 0.1));
}

TEST_CASE("Tango widens the outer walls where a line of gap fill would be short or narrow them", "[TangoWalls]")
{
    const auto ring = [](double radius, double hole_radius, double offset) {
        Polygon hole = circle(Vec2d(offset, 0.), hole_radius);
        hole.reverse();
        return ExPolygon(circle(Vec2d::Zero(), radius), hole);
    };
    const ExPolygon tooth({ Point::new_scale(0., -0.5), Point::new_scale(5., -1.5), Point::new_scale(11., -1.5), Point::new_scale(11., 1.5), Point::new_scale(5., 1.5), Point::new_scale(0., 0.5) });
    // On the outside of the first ring the thick part is just long enough for a line, on its inside it is not. That of the second is
    // longer, but only a little thicker than the widest walls fill.
    const ExPolygon part = GENERATE_COPY(ring(2.5, 1.6, 0.4), ring(3., 2.1, 0.4), tooth);

    CHECK(area_mm2(generate_tango_walls({ part }, two_nozzle_params()).gaps) < 0.35);
}

TEST_CASE("Tango inner walls of a larger nozzle go all around a ring", "[TangoWalls]")
{
    // Its facets do not line up, so the thickness varies around that from which the inner walls fit. As part of a block, a ring just
    // too thin for them gets gap fill.
    auto [on_block, thickness] = GENERATE(table<bool, double>({ { false, 1.8 }, { false, 1.835 }, { false, 1.87 }, { true, 1.66 }, { true, 1.72 } }));
    CAPTURE(on_block, thickness);
    Polygon hole = circle(Vec2d::Zero(), 8. - thickness);
    hole.rotate(PI / 32.);
    hole.reverse();
    ExPolygons part{ ExPolygon(circle(Vec2d::Zero(), 8.), hole) };
    if (on_block)
        part = union_ex(part, Polygons{ box(-20., -10., 0., 10.) });
    const TangoWalls walls = generate_tango_walls(part, two_nozzle_params());

    REQUIRE(walls.walls.size() == 2);
    CHECK(walls.walls.back().size() == (thickness == 1.66 ? 1 : 2));
    CHECK(open_area(walls, part) < 0.25);
}

TEST_CASE("Tango gives both sides of a ring the same wall count", "[TangoWalls]")
{
    // The thickness varies around that up to which the outer walls of a 0.6mm nozzle fill it. The inner ones have a 0.4mm nozzle.
    TangoWallsParams params  = wide_nozzle_params();
    params.inner           = default_params().inner;
    const double thickness = GENERATE(range(1.78, 1.82, 0.004));
    CAPTURE(thickness);
    Polygon hole = circle(Vec2d::Zero(), 8. - thickness, 64);
    hole.rotate(PI / 64.);
    hole.reverse();
    const TangoWalls walls = generate_tango_walls({ ExPolygon(circle(Vec2d::Zero(), 8., 64), hole) }, params);

    REQUIRE_FALSE(walls.walls.empty());
    // Inner walls on both sides, or on neither.
    CHECK(walls.walls.back().size() == 2);
}

TEST_CASE("Tango goes on with inner walls or gap fill where both would fit", "[TangoWalls]")
{
    auto [sides, inner_walls] = GENERATE(table<double, size_t>({ { 1.4, 0 }, { 2.2, 1 } }));
    CAPTURE(sides);
    const ExPolygons part  = union_ex(Polygons{ box(0., -0.5 * sides, 20., 0.5 * sides), box(20., -0.85, 24., 0.85), box(24., -0.5 * sides, 44., 0.5 * sides) });
    const TangoWalls   walls = generate_tango_walls(part, two_nozzle_params());

    CHECK((walls.walls.size() < 2 ? 0 : walls.walls[1].size()) == inner_walls);
    CHECK(open_area(walls, part) < 0.25);
}

TEST_CASE("Tango walls close a pocket too small for sparse infill", "[TangoWalls]")
{
    // The nominal walls leave a strip 0.69mm wide in the teeth, more than the 0.6mm that get gap fill. The rim beside it is closed.
    const double     min_infill_area = GENERATE(0., 15.);
    CAPTURE(min_infill_area);
    const ExPolygons part   = union_ex(Polygons{ box(0., 0., 30., 1.9), box(4., 1.8, 6.3, 5.4), box(12., 1.8, 14.3, 5.4), box(20., 1.8, 22.3, 5.4) });
    TangoWallsParams   params = default_params();
    params.min_infill_area  = min_infill_area * Slic3r::sqr(scaled<double>(1.));
    const TangoWalls   walls  = generate_tango_walls(part, params);

    if (min_infill_area == 0.) {
        CHECK(walls.inner_area.size() == 3);
        CHECK(area_mm2(walls.inner_area) > 3. * 2.);
    } else {
        CHECK(area_mm2(walls.inner_area) + area_mm2(walls.gaps) < 0.05);
        CHECK(open_area(walls, part) < 0.6);
    }
}

TEST_CASE("Tango leaves an area large enough for sparse infill to it", "[TangoWalls]")
{
    // The same strip along a bar between two crosswise ones, 10mm2 or 31mm2 large.
    auto [length, closed] = GENERATE(table<double, bool>({ { 16., true }, { 46., false } }));
    CAPTURE(length);
    TangoWallsParams params  = default_params();
    params.min_infill_area = 15. * Slic3r::sqr(scaled<double>(1.));
    const TangoWalls walls   = generate_tango_walls(union_ex(Polygons{ box(0., 0., 12., 1.9), box(5., 1.8, 7.3, 2. + length), box(0., 1.9 + length, 12., 3.8 + length) }), params);

    CHECK((area_mm2(walls.inner_area) < 0.05) == closed);
}

TEST_CASE("Tango keeps a pocket that wider walls would close only in part", "[TangoWalls]")
{
    // The walls around a hole in a square plate leave a pocket in each corner, which has two sides that do not face the hole.
    Polygon hole = circle(Vec2d(2.985, 2.985), 1.39);
    hole.reverse();
    const ExPolygons part{ ExPolygon(box(0., 0., 5.97, 5.97), hole) };
    TangoWallsParams   params = default_params();
    const double     before = area_mm2(generate_tango_walls(part, params).inner_area);
    params.min_infill_area  = 15. * Slic3r::sqr(scaled<double>(1.));

    CHECK(before > 1.);
    CHECK_THAT(area_mm2(generate_tango_walls(part, params).inner_area), WithinAbs(before, 0.001));
}

TEST_CASE("Tango walls fill the hole where bars cross with a loop", "[TangoWalls]")
{
    enum class Limits { Default, Wide, WideNozzle };
    // The walls go around the corners between the bars and leave a star shaped hole in the middle.
    auto [bars, thickness, limits, filled] = GENERATE(table<int, double, Limits, bool>({
        { 3, 1., Limits::Default, true }, { 3, 2.1, Limits::Default, true }, { 4, 1.7, Limits::Default, true },
        { 4, 1.3, Limits::Wide, true }, { 4, 2.1, Limits::Wide, true }, { 3, 1.5, Limits::WideNozzle, true },
        // Narrower than a line.
        { 3, 1.5, Limits::Default, false }, { 3, 1.1, Limits::WideNozzle, false } }));
    CAPTURE(bars, thickness, int(limits));
    Polygons shape;
    for (int i = 0; i < bars; ++i) {
        shape.push_back(box(-8., -0.5 * thickness, 8., 0.5 * thickness));
        shape.back().rotate(i * PI / bars);
    }
    const TangoWallsParams params = limits == Limits::Default ? default_params() : limits == Limits::Wide ? printer_params() : wide_nozzle_params();
    // Takes the loops in the middle out of the walls.
    const auto generate = [&shape](const TangoWallsParams &params) {
        TangoWalls                    walls = generate_tango_walls(union_ex(shape), params);
        Arachne::VariableWidthLines loops;
        for (Arachne::VariableWidthLines &lines : walls.walls) {
            const auto first = std::stable_partition(lines.begin(), lines.end(), [](const Arachne::ExtrusionLine &line) {
                return std::any_of(line.junctions.begin(), line.junctions.end(), [](const Arachne::ExtrusionJunction &junction) { return unscaled(junction.p).norm() > 0.8; });
            });
            loops.insert(loops.end(), first, lines.end());
            lines.erase(first, lines.end());
        }
        return std::make_pair(std::move(walls), std::move(loops));
    };

    const auto [walls, loops] = generate(params);
    const double hole = area_mm2(diff_ex(Polygons{ circle(Vec2d(0., 0.), 0.8) }, printed(walls)));
    CHECK(hole > 0.15);
    REQUIRE(loops.size() == (filled ? 1 : 0));
    if (filled) {
        const Arachne::ExtrusionLine &loop  = loops.front();
        const double                  width = unscaled(double(loop.junctions.front().w));
        CHECK(loop.is_closed);
        CHECK(loop.inset_idx == 1);
        CHECK(width >= unscaled(double(params.inner.min)));
        CHECK(width <= unscaled(double(params.inner.max)));
        CHECK_THAT(unscaled(double(loop.getLength())) * width, WithinRel(hole, 0.03));
        CHECK(area_mm2(walls.gaps) + area_mm2(walls.inner_area) < 0.1);
    }

    // Without gap fill the hole stays open.
    TangoWallsParams no_gap_fill = params;
    no_gap_fill.max_gap = 0;
    CHECK(generate(no_gap_fill).second.empty());
}

TEST_CASE("Tango leaves a strip between the walls to one line of gap fill", "[TangoWalls]")
{
    // The outer walls leave a strip 0.9mm wide.
    auto [length, loops] = GENERATE(table<double, size_t>({ { 1.5, 1 }, { 4., 0 } }));
    CAPTURE(length);
    const TangoWalls walls = generate_tango_walls(rectangle(length + 2. * 0.368, 0.9 + 2. * 0.368), two_nozzle_params());

    CHECK((walls.walls.size() < 2 ? 0 : walls.walls[1].size()) == loops);
    CHECK_THAT(area_mm2(walls.gaps), WithinAbs(loops > 0 ? 0. : length * 0.9, 0.1));
}

TEST_CASE("Tango gap fill lines reach the end of every arm of a gap", "[TangoWalls]")
{
    // What the walls of a snowflake leave in the middle, from the end of one arm on. The corners beside the upper arm split its axis.
    const std::vector<Vec2d> quarter = {
        { 9.209, 0. }, { 9.51, 0.532 }, { 8.918, 0.53 }, { 0.918, 0.53 }, { 1.351, 1.28 }, { 2.817, 3.819 }, { 3.119, 4.343 },
        { 3.635, 5.235 }, { 4.918, 7.458 }, { 5.216, 7.97 }, { 4.605, 7.975 }, { 4.294, 8.502 }, { 4., 7.988 }, { 2.992, 6.242 },
        { 2.913, 6.104 }, { 2.882, 5.973 }, { 2.883, 5.729 }, { 2.319, 4.591 }, { 2.179, 4.834 }, { 1.899, 4.349 }, { 0.433, 1.81 }, { 0., 1.06 } };
    Polygon half, star;
    for (const Vec2d &point : quarter)
        half.points.push_back(Point::new_scale(point.x(), point.y()));
    for (size_t i = quarter.size() - 1; i-- > 1;)
        half.points.push_back(Point::new_scale(-quarter[i].x(), quarter[i].y()));
    star = half;
    for (const Point &point : half.points)
        star.points.push_back(-point);
    const ExPolygon gap(star);
    REQUIRE(gap.is_valid());

    const ThickPolylines lines = tango_gap_lines(gap, gap_line_limits);
    CHECK(lines.size() == 3);
    for (const ThickPolyline &line : lines) {
        CHECK(unscaled(line.length()) > 18.);
        CHECK(*std::max_element(line.width.begin(), line.width.end()) <= gap_line_limits.max);
    }
    CHECK(area_mm2(diff_ex(ExPolygons{ gap }, printed(lines))) < 0.05 * area_mm2({ gap }));
}

TEST_CASE("Tango gap fill lines stay in the middle up to a blunt end", "[TangoWalls]")
{
    // Between walls the corners of the end reach out a little.
    const TangoWallsParams::Width limits{ 407079, 75000, 814158 };
    const double                  tip = GENERATE(0.02, 0.05, 0.1);
    CAPTURE(tip);
    const ExPolygon      gap({ Point::new_scale(0., 0.), Point::new_scale(10. - tip, 0.), Point::new_scale(10., -tip), Point::new_scale(10., 0.45 + tip),
                               Point::new_scale(10. - tip, 0.45), Point::new_scale(0., 0.45) });
    const ThickPolylines lines = tango_gap_lines(gap, limits);
    REQUIRE(lines.size() == 1);
    for (const Point &point : lines.front().points)
        CHECK_THAT(unscaled(double(point.y())), WithinAbs(0.225, 0.02));
    CHECK(unscaled(lines.front().length()) > 9.9);
}

TEST_CASE("Tango gap fill lines between fixed outer walls turn a corner in one piece", "[TangoWalls]")
{
    // Two strips that meet below the point of an inner wall.
    const ExPolygon               gap({ Point::new_scale(0., 0.), Point::new_scale(3., -5.196), Point::new_scale(3.404, -5.196), Point::new_scale(0.2, 0.354),
                                        Point::new_scale(0., 0.22), Point::new_scale(-0.2, 0.354), Point::new_scale(-3.404, -5.196), Point::new_scale(-3., -5.196) });
    const TangoWallsParams::Width limits{ 407079, 75000, 814158 };
    const auto                    area   = [](const ThickPolyline &line) {
        double sum = 0.;
        for (const ThickLine &piece : line.thicklines())
            sum += 0.5 * (piece.a_width + piece.b_width) * piece.length();
        return sum;
    };
    const ThickPolylines exact = tango_gap_lines(gap, limits), even = tango_gap_lines(gap, limits, true);
    REQUIRE(exact.size() == 1);
    REQUIRE(even.size() == 1);
    const auto in_bend = [](const ThickPolyline &line) {
        return std::count_if(line.points.begin(), line.points.end(), [](const Point &point) { return point.y() > scaled<coord_t>(-1.); }); };
    CHECK(in_bend(exact.front()) > 4);
    CHECK(in_bend(even.front()) == 2);
    CHECK_THAT(area(even.front()) / area(exact.front()), WithinAbs(1., 0.005));
}

TEST_CASE("Tango gap fill lines leave out gaps hardly longer than wide", "[TangoWalls]")
{
    // Left between three walls, with tips that make it long enough.
    const ExPolygon      corner({ Point::new_scale(0.68, 0.39), Point::new_scale(0.05, 0.73), Point::new_scale(-0.75, 0.74), Point::new_scale(-0.36, 0.2),
                                  Point::new_scale(-0.15, -0.09), Point::new_scale(0.22, -0.79) });
    const ThickPolylines lines = tango_gap_lines(corner, gap_line_limits);
    REQUIRE(lines.size() == 1);
    CHECK(unscaled(lines.front().length()) > 1.6);
    CHECK(tango_gap_lines(rectangle(1., 1.).front(), gap_line_limits).empty());
    CHECK(tango_gap_lines(ExPolygon(circle(Vec2d(0., 0.), 0.6)), gap_line_limits).empty());
}

TEST_CASE("Tango walls on both sides of a neck leave room for a line of gap fill", "[TangoWalls]")
{
    // The neck between the hole and the corner of the diagonals is 1.4mm wide.
    auto [left, right] = GENERATE(table<double, double>({ { 1.22, 1.47 }, { 1.34, 1.59 }, { 1.46, 1.47 }, { 1.58, 1.35 } }));
    CAPTURE(left, right);
    const ExPolygons part  = truss_joint(2., left, right);
    const TangoWalls   walls = generate_tango_walls(part, two_nozzle_params());

    double lo = 9., hi = 0.;
    for (const Arachne::ExtrusionLine &line : walls.walls.front())
        for (const Arachne::ExtrusionJunction &junction : line.junctions)
            if (const Vec2d at = unscaled(junction.p); std::abs(at.x()) < 0.35 && at.y() < -0.9 && at.y() > -2.5) {
                lo = std::min(lo, unscaled(double(junction.w)));
                hi = std::max(hi, unscaled(double(junction.w)));
            }
    CHECK(lo > 0.34);
    CHECK(hi < 0.38);
    CHECK(open_area_with_lines(walls, part) < 0.65);
}

TEST_CASE("Tango gap fill goes on through joints of arms too thin for inner walls", "[TangoWalls]")
{
    // Between the outer walls, two arms have room for one line. Those of 1.2mm are closed, which leaves the inner walls of the bar.
    auto [bar, arm, inner_walls] = GENERATE(table<double, double, size_t>({ { 1.9, 1.3, 0 }, { 1.9, 1.5, 0 }, { 2., 1.6, 0 }, { 1.9, 1.2, 1 } }));
    CAPTURE(bar, arm);
    Polygons shape{ box(-12., -0.5 * bar, 12., 0.5 * bar) };
    for (const double angle : { PI / 3., -PI / 3. }) {
        shape.push_back(box(0., -0.5 * arm, 7., 0.5 * arm));
        shape.back().rotate(angle);
    }
    const TangoWalls walls = generate_tango_walls(union_ex(shape), two_nozzle_params());

    CHECK((walls.walls.size() < 2 ? 0 : walls.walls[1].size()) == inner_walls);
    CHECK(walls.gaps.size() == (inner_walls > 0 ? 0 : 1));
}

TEST_CASE("Tango gap fill goes on up to the round end of a loop", "[TangoWalls]")
{
    const double thickness = GENERATE(1.4, 1.5, 1.6);
    CAPTURE(thickness);
    const ExPolygons part  = union_ex(Polygons{ box(0., -0.5 * thickness, 20., 0.5 * thickness),
                                                Polygon({ Point::new_scale(17., 0.), Point::new_scale(19.6, -1.3), Point::new_scale(34., -1.3), Point::new_scale(34., 1.3), Point::new_scale(19.6, 1.3) }) });
    const TangoWalls   walls = generate_tango_walls(part, two_nozzle_params());

    CHECK(walls.walls.size() == 2);
    CHECK(open_area_with_lines(walls, part) < 0.2);
}

TEST_CASE("Tango loops end in the middle of an arm too thin for them", "[TangoWalls]")
{
    // The inner walls of the top bar reach into both diagonals.
    auto [left, right] = GENERATE(table<double, double>({ { 1.58, 1.59 }, { 1.58, 1.71 } }));
    CAPTURE(left, right);
    const ExPolygons part  = truss_joint(2.4, left, right);
    const TangoWalls   walls = generate_tango_walls(part, two_nozzle_params());

    CHECK(walls.walls.size() == 2);
    CHECK(open_area_with_lines(walls, part) < 0.47);
}

TEST_CASE("Tango walls beside a hole widen only where that closes the space", "[TangoWalls]")
{
    // The space above the hole is too thin for infill, that in the corners is not.
    auto [top, side] = GENERATE(table<double, double>({ { 1.7, 1.4 }, { 1.8, 1.4 }, { 1.8, 1.6 }, { 1.9, 1.5 }, { 2., 1.5 } }));
    CAPTURE(top, side);
    const double     radius = 1.6, half = radius + side;
    const ExPolygons part   = diff_ex(Polygons{ box(-half, -4.6, half, radius + top) }, Polygons{ circle(Vec2d(0., 0.), radius, 64) });
    const TangoWalls   walls  = generate_tango_walls(part, default_params());

    REQUIRE(walls.walls.size() == 2);
    CHECK(walls.walls[1].size() == 2);
    double neck = 0., corners = 0., wide = 0.;
    for (const Arachne::ExtrusionLine &line : walls.walls[1])
        for (size_t i = 1; i < line.junctions.size(); ++i) {
            const Vec2d  from = unscaled(line.junctions[i - 1].p), to = unscaled(line.junctions[i].p);
            const double width = unscaled(double(std::min(line.junctions[i - 1].w, line.junctions[i].w)));
            if (to.y() < 0.)
                continue;
            if (std::abs(to.x()) < 0.5)
                neck = std::max(neck, width);
            else if (to.y() > radius && std::abs(to.x()) > radius)
                corners = std::max(corners, width);
            if (width > 0.45)
                wide += (to - from).norm();
        }
    CHECK(neck > 0.45);
    CHECK(corners < 0.43);
    CHECK(wide < 5.8);
    CHECK(open_area(walls, part) < 0.1);
}

TEST_CASE("Tango outer walls beside a hole leave little open in the corners with room for inner walls", "[TangoWalls]")
{
    // Only the outer walls fit above the hole.
    auto [top, side] = GENERATE(table<double, double>({ { 1.6, 1.4 }, { 1.7, 1.4 }, { 1.7, 1.6 } }));
    CAPTURE(top, side);
    const double     radius = 1.6, half = radius + side;
    const ExPolygons part   = diff_ex(Polygons{ box(-half, -4.6, half, radius + top) }, Polygons{ circle(Vec2d(0., 0.), radius, 64) });
    const TangoWalls   walls  = generate_tango_walls(part, wide_nozzle_params());

    double neck = 0.;
    for (const Arachne::ExtrusionLine &line : walls.walls[0])
        for (size_t i = 1; i < line.junctions.size(); ++i)
            if (const Vec2d at = unscaled(line.junctions[i].p); at.y() > radius && std::abs(at.x()) < 0.5)
                neck = std::max(neck, unscaled(double(std::min(line.junctions[i - 1].w, line.junctions[i].w))));
    CHECK(neck > 0.75);
    CHECK(open_area(walls, part) < 0.45);
}

TEST_CASE("Tango joins a short inner wall to a longer one beside it", "[TangoWalls]")
{
    // The centerlines of a 0.4mm and a 0.5mm wide wall are 0.45mm apart where they touch. The short one is 9mm long.
    auto [min_length, apart, inset_idx, joined] = GENERATE(table<double, double, size_t, bool>({
        { 20., 0.45, 2, true }, { 8., 0.45, 2, false }, { 20., 0.65, 2, false }, { 20., 0.45, 0, false } }));
    CAPTURE(min_length, apart, inset_idx);
    TangoWalls walls;
    walls.walls = { { box_wall(0., 0., 30., 10., 0.4, 1) }, { box_wall(10., apart, 13., apart + 1.5, 0.5, inset_idx) } };
    const double before = extruded_area(walls);
    join_short_walls(walls.walls, scaled<double>(min_length));

    REQUIRE(wall_count(walls) == (joined ? 1 : 2));
    if (! joined)
        return;
    const Arachne::ExtrusionLine &wall = walls.walls.front().front();
    CHECK(wall.is_closed);
    CHECK(wall.junctions.front() == wall.junctions.back());
    CHECK(wall.inset_idx == 1);
    CHECK_THAT(extruded_area(walls), WithinRel(before, 1e-4));
    // It turns aside in the middle of the side where both touch, and the two links lie side by side.
    std::vector<double> links;
    for (size_t i = 1; i < wall.size(); ++i) {
        const Vec2d from = unscale(wall.junctions[i - 1].p), to = unscale(wall.junctions[i].p);
        if (std::abs(std::abs(from.y() - to.y()) - apart) < 0.01) {
            CHECK_THAT(to.x(), WithinAbs(from.x(), 0.01));
            links.push_back(from.x());
        }
    }
    std::sort(links.begin(), links.end());
    REQUIRE(links.size() == 2);
    CHECK_THAT(links.front(), WithinAbs(11.275, 0.01));
    CHECK_THAT(links.back(), WithinAbs(11.725, 0.01));
}

TEST_CASE("Tango joins short inner walls until they are long enough", "[TangoWalls]")
{
    // A 14.4mm and an 11.2mm loop inside each other, both along the same long wall, and a 9mm one on its other side.
    auto [min_length, count] = GENERATE(table<double, size_t>({ { 10., 3 }, { 12., 2 }, { 20., 2 }, { 30., 1 } }));
    CAPTURE(min_length);
    TangoWalls walls;
    walls.walls = { { box_wall(0., 0., 30., 10., 0.4, 1) },
                    { box_wall(10., 0.4, 14., 3.6, 0.4, 2), box_wall(20., 8.1, 23., 9.6, 0.4, 2) },
                    { box_wall(10.4, 0.8, 13.6, 3.2, 0.4, 3) } };
    const double before = extruded_area(walls);
    join_short_walls(walls.walls, scaled<double>(min_length));

    CHECK(wall_count(walls) == count);
    CHECK_THAT(extruded_area(walls), WithinRel(before, 1e-4));
}

TEST_CASE("Tango walls print the same area once they are joined", "[TangoWalls]")
{
    // Parts that leave many short loops between their walls: a plate with a row of holes, an eccentric ring, and teeth on a rim.
    const int part_idx = GENERATE(0, 1, 2);
    CAPTURE(part_idx);
    Polygons part, holes;
    if (part_idx == 0) {
        part.push_back(box(0., 0., 32., 9.));
        for (int i = 0; i < 4; ++i)
            holes.push_back(circle(Vec2d(4.2 + 7.8 * i, 4.5), 3.));
    } else if (part_idx == 1) {
        part.push_back(circle(Vec2d(0., 0.), 4.5, 64));
        holes.push_back(circle(Vec2d(1.2, 0.), 2.2, 64));
    } else {
        part.push_back(box(0., 0., 30., 2.5));
        for (int i = 0; i < 4; ++i)
            part.push_back(box(2. + 7. * i, 2.4, 5.4 + 7. * i, 6.));
    }
    const ExPolygons outline = diff_ex(part, holes);
    TangoWallsParams   params  = default_params();
    params.wall_count = 6;
    TangoWalls     walls  = generate_tango_walls(outline, params);
    const size_t count  = wall_count(walls);
    const double before = extruded_area(walls), open = open_area(walls, outline);
    join_short_walls(walls.walls, scaled<double>(20.));

    CHECK(wall_count(walls) < count);
    CHECK_THAT(extruded_area(walls), WithinRel(before, 1e-3));
    CHECK(length_outside(walls, outline) < 0.01);
    CHECK(open_area(walls, outline) < open + 0.04 * double(count - wall_count(walls)));
    for_each_wall(walls, [](const Arachne::ExtrusionLine &wall) {
        CHECK(wall.is_closed);
        CHECK(wall.junctions.front().p == wall.junctions.back().p);
        // Clipping a wall against the layer below drops points that coincide.
        CHECK(std::adjacent_find(wall.junctions.begin(), wall.junctions.end(), [](const auto &a, const auto &b) { return a.p == b.p; }) == wall.junctions.end());
    });
}

TEST_CASE("Tango joins two inner walls whose corners meet, so that one line runs through", "[TangoWalls]")
{
    // Two diamonds side by side. Their corners overlap, touch, or leave room for both walls.
    auto [apart, joined] = GENERATE(table<double, bool>({ { -0.1, true }, { 0., true }, { 0.1, true }, { 0.4, false } }));
    CAPTURE(apart);
    const auto diamond = [](double center) {
        Arachne::ExtrusionLine line(1, false);
        line.is_closed = true;
        for (const Vec2d &point : { Vec2d(center - 3., 0.), Vec2d(center, 3.), Vec2d(center + 3., 0.), Vec2d(center, -3.), Vec2d(center - 3., 0.) })
            line.junctions.emplace_back(Point::new_scale(point), scaled<coord_t>(0.4), 1);
        return line;
    };
    TangoWalls walls;
    walls.walls = { {}, { diamond(0.), diamond(6. + apart) } };
    const auto   overlap = [&walls] { return extruded_area(walls) - area_mm2(union_ex(printed(walls))); };
    const double before  = overlap(), length = 4. * std::sqrt(18.);
    join_pinched_walls(walls.walls);

    REQUIRE(wall_count(walls) == (joined ? 1 : 2));
    for_each_wall(walls, [joined = joined](const Arachne::ExtrusionLine &wall) { CHECK(wall.is_closed != joined); });
    if (! joined)
        return;
    CHECK(overlap() < before - 0.08);
    // Only the two ends beside the joint are left out.
    CHECK(unscaled(double(walls.walls[1].front().getLength())) > 2. * length - 1.);
}

TEST_CASE("Tango prints one line through a neck with room for only one inner wall", "[TangoWalls]")
{
    // Two rooms with a short neck between them, where the inner walls of both sides ran over each other.
    const double thickness = GENERATE(1.14, 1.16, 1.2);
    CAPTURE(thickness);
    const double     low = 3. - 0.5 * thickness, high = 3. + 0.5 * thickness;
    const ExPolygons part{ ExPolygon(Polygon::new_scale({ { 0., 0. }, { 5., 0. }, { 6., low }, { 7., 0. }, { 12., 0. }, { 12., 6. }, { 7., 6. }, { 6., high }, { 5., 6. }, { 0., 6. } })) };
    TangoWallsParams params = default_params();
    params.wall_count       = 2;
    TangoWalls   walls   = generate_tango_walls(part, params);
    const auto   overlap = [&walls] { return extruded_area(walls) - area_mm2(union_ex(printed(walls))); };
    const double before = overlap(), open = open_area(walls, part);
    join_pinched_walls(walls.walls);

    REQUIRE(walls.walls[1].size() == 1);
    CHECK_FALSE(walls.walls[1].front().is_closed);
    CHECK(overlap() < before - 0.15);
    CHECK(open_area(walls, part) < open + 0.15);
    CHECK(length_outside(walls, part) < 0.01);
}

TEST_CASE("Tango finds the rooms too small for infill", "[TangoWalls]")
{
    TangoWallsParams params  = default_params();
    params.min_infill_area = 15. * Slic3r::sqr(scaled<double>(1.));
    const auto rooms = [&params](const Polygons &area) { return area_mm2(tango_small_rooms(union_ex(area), params)); };

    CHECK_THAT(rooms({ box(0., 0., 3., 4.) }), WithinAbs(12., 0.01));
    CHECK(rooms({ box(0., 0., 4., 4.) }) == 0.);
    // Too narrow for two lines of solid infill, and for more than one of gap fill.
    CHECK_THAT(rooms({ box(0., 0., 30., 0.7) }), WithinAbs(21., 0.01));
    CHECK(rooms({ box(0., 0., 30., 0.5) }) == 0.);
    // Beside a large room, with the neck between both.
    CHECK_THAT(rooms({ box(0., 0., 10., 10.), box(9.9, 4., 13., 4.7), box(13., 3., 16., 6.) }), WithinAbs(9. + 3. * 0.7, 0.05));
}

namespace {

// The area that lines with round ends cover, in mm2.
double covered_area(const TangoWalls &walls)
{
    Polygons out;
    for_each_wall(walls, [&out](const Arachne::ExtrusionLine &line) {
        for (size_t i = 1; i < line.size(); ++i)
            append(out, offset(Polyline(line.junctions[i - 1].p, line.junctions[i].p), 0.5f * float(line.junctions[i].w), jtRound, scaled<double>(0.002), etOpenRound));
    });
    return area_mm2(union_ex(out));
}

void shape_corners(TangoWalls &walls, const ExPolygons &part, TangoCornerType type, bool outer_walls, const TangoWallsParams &params = tango_params(4),
                   double infill_depth = 2.4)
{
    TangoCorners corners;
    corners.type         = type;
    corners.outer_walls  = outer_walls;
    corners.infill_depth = scaled<double>(infill_depth);
    shape_inner_corners(walls.walls, walls.inner_area, walls.gaps, part, corners, params);
}

// The junctions of the closed walls of a depth within a distance of a point.
std::vector<Point> bends_near(const TangoWalls &walls, size_t depth, const Point &center, double distance)
{
    std::vector<Point> out;
    for (const Arachne::ExtrusionLine &line : walls.walls[depth])
        for (size_t i = 1; i < line.size(); ++i)
            if ((line.junctions[i].p - center).cast<double>().norm() < scaled<double>(distance))
                out.push_back(line.junctions[i].p);
    return out;
}

} // namespace

TEST_CASE("Tango shapes the walls around an inner corner", "[TangoWalls]")
{
    const Point      corner = Point::new_scale(10., 10.);
    // In both directions, and starting at the corner or elsewhere.
    Polygon          contour({ corner, Point::new_scale(10., 20.), Point::new_scale(0., 20.), Point::new_scale(0., 0.), Point::new_scale(20., 0.), Point::new_scale(20., 10.) });
    std::rotate(contour.points.begin(), contour.points.begin() + GENERATE(0, 1, 5), contour.points.end());
    const ExPolygons part{ ExPolygon(contour) };
    const TangoWalls sharp = generate_tango_walls(part, tango_params(3));
    REQUIRE(sharp.walls.size() == 3);

    const TangoCornerType type        = GENERATE(TangoCornerType::Sharp, TangoCornerType::Round, TangoCornerType::Chamfer);
    const bool               outer_walls = GENERATE(false, true);
    CAPTURE(int(type), outer_walls);
    TangoWalls walls = sharp;
    shape_corners(walls, part, type, outer_walls);

    for (size_t depth = 0; depth < 3; ++depth) {
        CAPTURE(depth);
        const std::vector<Point> bends = bends_near(walls, depth, corner, 2.);
        if (type == TangoCornerType::Sharp || (depth == 0 && ! outer_walls)) {
            CHECK(bends == bends_near(sharp, depth, corner, 2.));
            CHECK(bends.size() == 1);
            continue;
        }
        // The arc of the outer wall is too small for more than two points.
        if (type == TangoCornerType::Chamfer || depth == 0)
            CHECK(bends.size() == 2);
        else
            CHECK(bends.size() > 2);
        // As far from the corner of the outline, or that of the outer wall, as the wall is from its sides.
        const Point  center = outer_walls ? corner : Point::new_scale(9.8, 9.8);
        const double radius = 0.4 * double(depth) + (outer_walls ? 0.2 : 0.);
        double       least  = 100., most = 0.;
        for (const Arachne::ExtrusionLine &line : walls.walls[depth])
            for (size_t i = 1; i < line.size(); ++i)
                least = std::min(least, unscaled(Line(line.junctions[i - 1].p, line.junctions[i].p).distance_to(center)));
        for (const Point &bend : bends)
            most = std::max(most, unscaled((bend - center).cast<double>().norm()));
        CHECK_THAT(least, WithinAbs(radius, 0.002));
        CHECK_THAT(most, WithinAbs(type == TangoCornerType::Chamfer ? radius / std::cos(PI / 8.) : radius, 0.02));
    }
    for_each_wall(walls, [](const Arachne::ExtrusionLine &line) { CHECK(line.junctions.front().p == line.junctions.back().p); });
    // Infill gets what the walls leave.
    if (type == TangoCornerType::Round)
        CHECK_THAT(covered_area(walls) + area_mm2(walls.inner_area), WithinAbs(area_mm2(part), outer_walls ? 0.2 : 0.23));
    CHECK(area_mm2(walls.inner_area) >= area_mm2(sharp.inner_area));
    CHECK((area_mm2(walls.inner_area) > area_mm2(sharp.inner_area) + 0.05) == (type != TangoCornerType::Sharp));
}

// Bars that cross, which the walls fill, and an arm beside a body with infill.
const std::vector<Polygons> thin_corners = {
    { box(0., 9., 20., 11.), box(9., 0., 11., 20.) },
    { box(0., 8.3, 20., 11.7), box(8.3, 0., 11.7, 20.) },
    { box(0., 0., 10., 10.), box(9., 4., 20., 6.) }
};

TEST_CASE("Tango corners between thin parts stay sharp unless told otherwise", "[TangoWalls]")
{
    const size_t        shape = GENERATE(0, 1, 2);
    const ExPolygons    part  = union_ex(thin_corners[shape]);
    const TangoWalls sharp = generate_tango_walls(part, tango_params(4));
    TangoWalls       walls = sharp;
    shape_corners(walls, part, TangoCornerType::Auto, true);
    CHECK(extruded_area(walls) == extruded_area(sharp));
    CHECK(area_mm2(walls.inner_area) == area_mm2(sharp.inner_area));
    CHECK(area_mm2(walls.gaps) == area_mm2(sharp.gaps));

    const TangoCornerType type = GENERATE(TangoCornerType::Round, TangoCornerType::Chamfer);
    CAPTURE(int(type));
    shape_corners(walls, part, type, true);
    // The outer wall has a curve at each corner: 4 in the crossing and 2 beside the arm, where two points take the place of one.
    // An arc as small as that gets no more of them either, or its pieces would be tiny.
    size_t before = 0, after = 0;
    for (const Arachne::ExtrusionLine &line : sharp.walls.front())
        before += line.size();
    for (const Arachne::ExtrusionLine &line : walls.walls.front())
        after += line.size();
    const size_t corners = shape == 2 ? 2 : 4;
    CHECK(after == before + corners);
    // What the curves leave goes to infill or gap fill.
    const double open_before = area_mm2(part) - covered_area(sharp) - area_mm2(sharp.inner_area) - area_mm2(sharp.gaps);
    const double open_after  = area_mm2(part) - covered_area(walls) - area_mm2(walls.inner_area) - area_mm2(walls.gaps);
    CHECK(open_after < open_before + 0.1);
    CHECK(area_mm2(walls.inner_area) + area_mm2(walls.gaps) > area_mm2(sharp.inner_area) + area_mm2(sharp.gaps) + 0.05);
}

TEST_CASE("Tango closes the hole that curves leave in a crossing with a loop", "[TangoWalls]")
{
    const ExPolygons          part   = union_ex(Polygons{ box(0., 9., 20., 11.), box(9., 0., 11., 20.) });
    const TangoWallsParams params = default_params();
    const TangoWalls       sharp  = generate_tango_walls(part, params);
    TangoWalls             walls  = sharp;
    shape_corners(walls, part, GENERATE(TangoCornerType::Round, TangoCornerType::Chamfer), true, params);
    REQUIRE(walls.walls.size() == 2);
    const Arachne::ExtrusionLine &loop = walls.walls.back().back();
    CHECK(walls.walls.back().size() == sharp.walls.back().size() + 1);
    CHECK(loop.is_closed);
    CHECK(loop.inset_idx == 1);
    CHECK(get_extents(loop.toPolygon()).contains(Point::new_scale(10., 10.)));
    CHECK(area_mm2(part) - covered_area(walls) - area_mm2(walls.gaps) < area_mm2(part) - covered_area(sharp) - area_mm2(sharp.gaps) + 0.1);
}

// A step as short as a chamfer of the inner walls is long, and sharp corners with gaps between the tips of the walls.
TEST_CASE("Tango corners take the place of sharp ones without holes or overlaps", "[TangoWalls]")
{
    const Polygon step({ Point::new_scale(0., 0.), Point::new_scale(30., 0.), Point::new_scale(30., 11.), Point::new_scale(15., 11.), Point::new_scale(15., 10.), Point::new_scale(0., 10.) });
    const Polygon notch({ Point::new_scale(0., 0.), Point::new_scale(30., 0.), Point::new_scale(30., 20.), Point::new_scale(18., 20.), Point::new_scale(15., 10.), Point::new_scale(12., 20.), Point::new_scale(0., 20.) });
    const ExPolygons    part{ ExPolygon(GENERATE_COPY(step, notch)) };
    const TangoWalls sharp = generate_tango_walls(part, tango_params(4));
    TangoWalls       walls = sharp;
    const TangoCornerType type        = GENERATE(TangoCornerType::Round, TangoCornerType::Chamfer);
    const bool               outer_walls = GENERATE(false, true);
    CAPTURE(int(type), outer_walls);
    shape_corners(walls, part, type, outer_walls);

    const auto total = [](const TangoWalls &all) { return covered_area(all) + area_mm2(all.inner_area) + area_mm2(all.gaps); };
    CHECK(area_mm2(walls.inner_area) > area_mm2(sharp.inner_area));
    CHECK_THAT(total(walls), WithinAbs(total(sharp), 0.25));
    CHECK(total(walls) < area_mm2(part) + 0.05);
}

TEST_CASE("Tango rounds the corners with infill behind them if it may choose", "[TangoWalls]")
{
    // An L with an arm that the walls fill.
    const ExPolygons part = union_ex(Polygons{ box(0., 0., 20., 10.), box(0., 0., 10., 20.), box(19., 4., 30., 6.) });
    TangoWalls    walls = generate_tango_walls(part, tango_params(3)), round = walls;
    const TangoWalls sharp = walls;
    shape_corners(walls, part, TangoCornerType::Auto, true);
    shape_corners(round, part, TangoCornerType::Round, true);
    for (size_t depth = 0; depth < 3; ++depth) {
        CAPTURE(depth);
        CHECK(bends_near(walls, depth, Point::new_scale(10., 10.), 2.) == bends_near(round, depth, Point::new_scale(10., 10.), 2.));
        CHECK(bends_near(walls, depth, Point::new_scale(10., 10.), 2.).size() > (depth == 0 ? 1 : 3));
        CHECK(bends_near(walls, depth, Point::new_scale(20., 5.), 2.) == bends_near(sharp, depth, Point::new_scale(20., 5.), 2.));
    }
    CHECK(bends_near(round, 0, Point::new_scale(20., 5.), 2.).size() > bends_near(sharp, 0, Point::new_scale(20., 5.), 2.).size());
}

TEST_CASE("Tango keeps the corners at narrow strips of infill sharp if it may choose", "[TangoWalls]")
{
    // Three bars that meet, with room for two or three lines of infill inside.
    const ExPolygons part = union_ex(Polygons{ box(0., 0., 30., 4.), box(13., 0., 17., 20.) });
    TangoWalls       walls = generate_tango_walls(part, tango_params(3)), round = walls;
    const TangoWalls sharp = walls;
    REQUIRE(area_mm2(sharp.inner_area) > 20.);
    shape_corners(walls, part, TangoCornerType::Auto, false);
    shape_corners(round, part, TangoCornerType::Round, false);
    const Point corner = Point::new_scale(13., 4.);
    CHECK(bends_near(walls, 2, corner, 2.) == bends_near(sharp, 2, corner, 2.));
    CHECK(bends_near(round, 2, corner, 2.).size() > bends_near(sharp, 2, corner, 2.).size());

    // With less infill asked for, they are round too.
    TangoWalls shallow = sharp;
    shape_corners(shallow, part, TangoCornerType::Auto, false, tango_params(4), 0.4);
    CHECK(bends_near(shallow, 2, corner, 2.) == bends_near(round, 2, corner, 2.));
}

TEST_CASE("Tango curves leave no hole for a line of gap fill beside a thin arm", "[TangoWalls]")
{
    const ExPolygons part   = union_ex(Polygons{ box(0., 0., 20., 10.), box(19., 4.05, 30., 5.95) });
    TangoWallsParams params = default_params();
    params.wall_count       = 3;
    TangoWalls               walls       = generate_tango_walls(part, params);
    const std::vector<Point> sharp       = bends_near(walls, 1, Point::new_scale(20., 5.), 2.);
    const TangoCornerType    type        = GENERATE(TangoCornerType::Round, TangoCornerType::Chamfer);
    const bool               outer_walls = GENERATE(false, true);
    CAPTURE(int(type), outer_walls);
    shape_corners(walls, part, type, outer_walls, params);
    CHECK(bends_near(walls, 1, Point::new_scale(20., 5.), 2.).size() > sharp.size());
    CHECK(opening_ex(walls.gaps, 0.5f * float(params.inner.min)).empty());
}

TEST_CASE("Tango walls have no more points on a curve than it needs", "[TangoWalls]")
{
    // A ring with a changing thickness, which the walls follow.
    Polygon outer, hole;
    for (int i = 0; i < 720; ++i) {
        const double angle = i * PI / 360.;
        outer.points.push_back(Point::new_scale(10. * std::cos(angle), 10. * std::sin(angle)));
        hole.points.push_back(Point::new_scale(8.8 * std::cos(angle) + 0.2, 8.8 * std::sin(angle)));
    }
    hole.make_clockwise();
    const TangoWalls walls = generate_tango_walls({ ExPolygon(outer, hole) }, tango_params(1));
    REQUIRE(walls.walls.size() == 1);
    CHECK(walls.walls.front().size() == 2);
    for (const Arachne::ExtrusionLine &wall : walls.walls.front()) {
        CAPTURE(wall.size());
        CHECK(wall.size() < 160);
    }
}

// A closed wall through points, each with the width of the wall from there on.
Arachne::ExtrusionLine wall_through(const std::vector<Vec3d> &points, size_t inset_idx)
{
    Arachne::ExtrusionLine line(inset_idx, false);
    line.is_closed = true;
    for (const Vec3d &point : points)
        line.junctions.emplace_back(Point::new_scale(point.x(), point.y()), scaled<coord_t>(point.z()), coord_t(inset_idx));
    line.junctions.push_back(line.junctions.front());
    return line;
}

TEST_CASE("Tango puts a slant where an inner wall steps aside to change its width", "[TangoWalls]")
{
    // The step is at (10, 0), and the wall starts elsewhere or right there.
    std::vector<Vec3d> points{ { 0., 0., 0.45 }, { 10., 0., 0.45 }, { 10., 0.15, 0.63 }, { 20., 0.15, 0.63 }, { 20., 10., 0.63 }, { 0., 10., 0.45 } };
    std::rotate(points.begin(), points.begin() + GENERATE(0, 1, 2, 3), points.end());
    std::vector<Arachne::VariableWidthLines> walls{ {}, {}, { wall_through(points, 2) } };
    straighten_steps(walls);
    REQUIRE(walls[2].size() == 1);
    const Arachne::ExtrusionLine &wall = walls[2].front();
    CHECK(wall.is_closed);
    CHECK(wall.junctions.front().p == wall.junctions.back().p);
    CHECK_THAT(unscaled(double(wall.getLength())), WithinAbs(60., 0.5));
    // No turn near the step is sharper than the slant, about 20 degrees.
    for (size_t i = 1; i + 1 < wall.size(); ++i)
        if (const Point &here = wall.junctions[i].p; (here - Point::new_scale(10., 0.)).cast<double>().norm() < scaled<double>(2.)) {
            const Vec2d in = (here - wall.junctions[i - 1].p).cast<double>().normalized(), out = (wall.junctions[i + 1].p - here).cast<double>().normalized();
            CHECK(in.dot(out) > 0.9);
        }
}

TEST_CASE("Tango leaves the steps of the part and those of the outer wall", "[TangoWalls]")
{
    // Too long for the change in width, without one, and in the outer wall.
    const auto [step, width, depth] = GENERATE(table<double, double, size_t>({ { 0.25, 0.5, 2 }, { 0.15, 0.45, 2 }, { 0.15, 0.63, 0 } }));
    CAPTURE(step, width, depth);
    const std::vector<Vec3d> points{ { 0., 0., 0.45 }, { 10., 0., 0.45 }, { 10., step, width }, { 20., step, width }, { 20., 10., width }, { 0., 10., 0.45 } };
    std::vector<Arachne::VariableWidthLines> walls(3);
    walls[depth].push_back(wall_through(points, depth));
    const auto before = walls[depth].front().junctions;
    straighten_steps(walls);
    CHECK(walls[depth].front().junctions == before);
}

TEST_CASE("Tango removes a spike from an inner wall", "[TangoWalls]")
{
    const std::vector<Vec3d> points{ { 0., 0., 0.45 }, { 9.95, 0., 0.45 }, { 10., 0.2, 0.45 }, { 10.05, 0., 0.45 }, { 20., 0., 0.45 }, { 20., 10., 0.45 }, { 0., 10., 0.45 } };
    std::vector<Arachne::VariableWidthLines> walls{ {}, { wall_through(points, 1) } };
    straighten_steps(walls);
    CHECK(get_extents(walls[1].front().toPolygon()).contains(Point::new_scale(10., 5.)));
    for (const Arachne::ExtrusionJunction &junction : walls[1].front().junctions)
        CHECK((junction.p.y() < scaled<coord_t>(0.01) || junction.p.y() > scaled<coord_t>(9.)));
}
