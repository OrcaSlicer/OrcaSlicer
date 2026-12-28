#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/PortableRandom.hpp"
#include "libslic3r/libslic3r.h"

#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <random>
#include <utility>

using namespace Slic3r;

namespace {

Polygon square(double x0, double y0, double size)
{
    return Polygon{ Point::new_scale(x0, y0), Point::new_scale(x0 + size, y0), Point::new_scale(x0 + size, y0 + size),
                    Point::new_scale(x0, y0 + size) };
}

Polyline polyline(std::initializer_list<Vec2d> points)
{
    Polyline out;
    for (const Vec2d &p : points)
        out.points.emplace_back(Point::new_scale(p.x(), p.y()));
    return out;
}

// A 10 mm square with a 2 mm square hole at its center.
ExPolygon square_with_hole()
{
    ExPolygon expoly(square(0., 0., 10.));
    Polygon   hole = square(4., 4., 2.);
    hole.reverse();
    expoly.holes.emplace_back(std::move(hole));
    return expoly;
}

// A wavy band around the origin, open to the right, of radii 20 to 30 mm and 1200 edges, with twelve holes along it.
ExPolygon wavy_c_shape()
{
    constexpr int steps = 600;
    const auto    at    = [](double radius, double angle) {
        return Point::new_scale(radius * std::cos(angle), radius * std::sin(angle));
    };
    const auto angle = [](int i) { return 0.3 + (2. * PI - 0.6) * i / (steps - 1); };
    ExPolygon  out;
    for (int i = 0; i < steps; ++i)
        out.contour.points.emplace_back(at(30. + 0.5 * std::sin(0.9 * i), angle(i)));
    for (int i = steps - 1; i >= 0; --i)
        out.contour.points.emplace_back(at(20. + 0.5 * std::sin(0.7 * i), angle(i)));
    for (int i = 0; i < 12; ++i) {
        const double a    = angle(25 + 50 * i);
        Polygon      hole = square(25. * std::cos(a) - 1.5, 25. * std::sin(a) - 1.5, 3.);
        hole.reverse();
        out.holes.emplace_back(std::move(hole));
    }
    return out;
}

} // namespace

TEST_CASE("A polyline running inside an expolygon is contained in it", "[ExPolygon]")
{
    const ExPolygon expoly = square_with_hole();
    CHECK(expoly.contains(polyline({ { 1., 1. }, { 9., 1. }, { 9., 9. } })));
}

TEST_CASE("A polyline leaving an expolygon is not contained in it", "[ExPolygon]")
{
    const ExPolygon expoly = square_with_hole();
    // Out through the contour, far beyond the bounding box and just past it.
    CHECK_FALSE(expoly.contains(polyline({ { 1., 1. }, { 20., 1. } })));
    CHECK_FALSE(expoly.contains(polyline({ { 1., 1. }, { 10.01, 1. } })));
    // Across the hole.
    CHECK_FALSE(expoly.contains(polyline({ { 1., 5. }, { 9., 5. } })));
}

TEST_CASE("A polyline within the bounding box but outside of a concave expolygon is not contained in it", "[ExPolygon]")
{
    // An L shape: the 10 mm square without its top right 5 mm quarter.
    const ExPolygon l_shape(Polygon{ Point::new_scale(0., 0.), Point::new_scale(10., 0.), Point::new_scale(10., 5.),
                                     Point::new_scale(5., 5.), Point::new_scale(5., 10.), Point::new_scale(0., 10.) });
    CHECK_FALSE(l_shape.contains(polyline({ { 1., 1. }, { 9., 1. }, { 9., 9. } })));
    CHECK(l_shape.contains(polyline({ { 1., 1. }, { 9., 1. }, { 4., 4. }, { 1., 9. } })));
}

TEST_CASE("A polyline is contained in an expolygon of many edges as the whole of its outlines tells", "[ExPolygon]")
{
    const ExPolygon band = wavy_c_shape();
    REQUIRE(band.contour.is_counter_clockwise());

    SECTION("Far from every edge, inside and outside")
    {
        // Half way between two holes on the left, in a hole, in the middle the band goes round, and in its opening.
        const double a = 0.3 + (2. * PI - 0.6) * 300. / 599.;
        const double x = 25. * std::cos(a), y = 25. * std::sin(a);
        CHECK(band.contains(polyline({ { x, y }, { x + 0.1, y + 0.1 } })));
        const Point hole = band.holes.front().centroid();
        CHECK_FALSE(band.contains(Polyline(hole, hole + Point::new_scale(0.1, 0.1))));
        CHECK_FALSE(band.contains(polyline({ { 0., 0. }, { 1., 1. } })));
        CHECK_FALSE(band.contains(polyline({ { 25., 0. }, { 26., 1. } })));
    }

    SECTION("Along each edge, both ways, and from corner to corner of a hole")
    {
        // On an edge itself Clipper may answer either way: the same as for the whole of the outlines.
        size_t inside = 0, outside = 0, wrong = 0;
        for (const Polygon &outline : to_polygons(band))
            for (const Line &edge : outline.lines())
                for (const Polyline &path : { Polyline(edge.a, edge.b), Polyline(edge.b, edge.a) }) {
                    const bool whole = diff_pl(path, band).empty();
                    ++(whole ? inside : outside);
                    if (band.contains(path) != whole)
                        ++wrong;
                }
        CAPTURE(inside, outside);
        CHECK(wrong == 0);
        CHECK(inside + outside == 2 * (1200 + 12 * 4));
        for (const Polygon &hole : band.holes)
            CHECK_FALSE(band.contains(Polyline(hole[0], hole[2])));
    }

    SECTION("Anywhere, short and long")
    {
        std::mt19937 random(20261228);
        const auto   draw = [&random](double reach) {
            const double x = portable::random_between(random, -reach, reach);
            const double y = portable::random_between(random, -reach, reach);
            return Vec2d(x, y);
        };
        size_t inside = 0, outside = 0, wrong = 0;
        int    first_wrong = -1;
        for (int i = 0; i < 3000; ++i) {
            const double reach = i % 3 == 0 ? 12. : i % 3 == 1 ? 3. : 0.5;
            Vec2d        p     = draw(32.);
            Polyline     path  = polyline({ p });
            for (int k = 0; k < 1 + i % 2; ++k) {
                p += draw(reach);
                path.points.emplace_back(Point::new_scale(p.x(), p.y()));
            }
            const bool whole = diff_pl(path, band).empty();
            ++(whole ? inside : outside);
            if (band.contains(path) != whole && ++wrong == 1)
                first_wrong = i;
        }
        CAPTURE(first_wrong);
        CHECK(wrong == 0);
        CHECK(inside > 300);
        CHECK(outside > 300);
    }
}
