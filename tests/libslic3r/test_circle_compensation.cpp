#include <catch2/catch_all.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/CircleCompensation.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/libslic3r.h"

#include <cmath>
#include <cstddef>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

// Regular polygon with the given number of vertices on a circle (mm), counter-clockwise.
Polygon regular_polygon(double radius, size_t vertices, const Vec2d &center = Vec2d::Zero())
{
    Polygon out;
    for (size_t i = 0; i < vertices; ++i) {
        const double angle = 2. * PI * double(i) / double(vertices);
        out.points.emplace_back(scaled<coord_t>(center.x() + radius * std::cos(angle)), scaled<coord_t>(center.y() + radius * std::sin(angle)));
    }
    return out;
}

Polygon hole_polygon(double radius, size_t vertices, const Vec2d &center = Vec2d::Zero())
{
    Polygon out = regular_polygon(radius, vertices, center);
    out.make_clockwise();
    return out;
}

// Diameter (mm) of a polygon detected as a circle, or -1.
double detected_diameter(const Polygon &polygon)
{
    Point  center;
    double diameter = 0.;
    return detect_circle(polygon, center, diameter) ? unscale<double>(diameter) : -1.;
}

// Constant offsets only, so the expected sizes follow from these values alone.
CircleCompensationParams constant_params()
{
    CircleCompensationParams params;
    params.contour_offset = 0.05;
    params.contour_min    = -0.1;
    params.contour_max    = 0.1;
    params.hole_offset    = 0.15;
    params.hole_min       = 0.;
    params.hole_max       = 0.2;
    params.diameter_limit = 50.;
    return params;
}

} // namespace

TEST_CASE("A finely tessellated circle is detected with its diameter", "[CircleCompensation]")
{
    const size_t vertices = GENERATE(16, 64, 256);
    const double radius   = GENERATE(1.5, 5., 20.);
    CAPTURE(vertices, radius);
    CHECK_THAT(detected_diameter(regular_polygon(radius, vertices)), WithinAbs(2. * radius, 0.001));
    CHECK_THAT(detected_diameter(hole_polygon(radius, vertices)), WithinAbs(2. * radius, 0.001));
}

TEST_CASE("Squares and polygons with few sides are not detected as circles", "[CircleCompensation]")
{
    const size_t vertices = GENERATE(4, 6, 8, 10);
    CAPTURE(vertices);
    CHECK(detected_diameter(regular_polygon(5., vertices)) < 0.);
}

TEST_CASE("An ellipse is not detected as a circle", "[CircleCompensation]")
{
    Polygon ellipse;
    for (size_t i = 0; i < 64; ++i) {
        const double angle = 2. * PI * double(i) / 64.;
        ellipse.points.emplace_back(scaled<coord_t>(5.5 * std::cos(angle)), scaled<coord_t>(5. * std::sin(angle)));
    }
    CHECK(detected_diameter(ellipse) < 0.);
}

TEST_CASE("Circle compensation offsets follow the formula and are clamped", "[CircleCompensation]")
{
    CircleCompensationParams params;
    params.speed                 = 200.;
    params.contour_speed_coef    = 0.0001; // 0.02 mm at 200 mm/s
    params.contour_diameter_coef = 0.01;
    params.contour_offset        = -0.05;
    params.contour_min           = -0.04;
    params.contour_max           = 0.05;
    params.hole_speed_coef       = 0.;
    params.hole_diameter_coef    = -0.01;
    params.hole_offset           = 0.25;
    params.hole_min              = 0.08;
    params.hole_max              = 0.2;

    // 0.02 + 0.01 * 4 - 0.05 = 0.01
    CHECK_THAT(circle_contour_offset(params, 4.), WithinAbs(0.01, 1e-9));
    // 0.02 + 0.01 * 0.5 - 0.05 = -0.025, inside the limits
    CHECK_THAT(circle_contour_offset(params, 0.5), WithinAbs(-0.025, 1e-9));
    // 0.02 + 0.01 * 20 - 0.05 = 0.17, clamped to 0.05
    CHECK_THAT(circle_contour_offset(params, 20.), WithinAbs(0.05, 1e-9));
    // -0.01 * 10 + 0.25 = 0.15
    CHECK_THAT(circle_hole_offset(params, 10.), WithinAbs(0.15, 1e-9));
    // -0.01 * 2 + 0.25 = 0.23, clamped to 0.2
    CHECK_THAT(circle_hole_offset(params, 2.), WithinAbs(0.2, 1e-9));
    // -0.01 * 30 + 0.25 = -0.05, clamped to 0.08
    CHECK_THAT(circle_hole_offset(params, 30.), WithinAbs(0.08, 1e-9));

    // The user offset is a diameter change: positive shrinks contours and enlarges holes by half of it per side.
    params.manual_offset = 0.1;
    CHECK_THAT(circle_contour_offset(params, 4.), WithinAbs(0.01 - 0.05, 1e-9));
    CHECK_THAT(circle_hole_offset(params, 10.), WithinAbs(0.15 + 0.05, 1e-9));
}

TEST_CASE("A circular contour and a circular hole are resized by their offsets", "[CircleCompensation]")
{
    ExPolygon ring;
    ring.contour = regular_polygon(10., 128);
    ring.holes.emplace_back(hole_polygon(4., 128));

    REQUIRE(compensate_circles(ring, constant_params()));
    REQUIRE(ring.holes.size() == 1);
    // Contour radius grows by contour_offset (0.05), hole radius by hole_offset (0.15).
    CHECK_THAT(detected_diameter(ring.contour), WithinAbs(2. * (10. + 0.05), 0.01));
    CHECK_THAT(detected_diameter(ring.holes.front()), WithinAbs(2. * (4. + 0.15), 0.01));
    CHECK(ring.holes.front().is_clockwise());
}

TEST_CASE("Holes in a square plate are enlarged and the square contour is kept", "[CircleCompensation]")
{
    ExPolygon plate;
    plate.contour = Polygon({ { scaled<coord_t>(-20.), scaled<coord_t>(-20.) }, { scaled<coord_t>(20.), scaled<coord_t>(-20.) },
                              { scaled<coord_t>(20.), scaled<coord_t>(20.) }, { scaled<coord_t>(-20.), scaled<coord_t>(20.) } });
    plate.holes.emplace_back(hole_polygon(1.5, 64, Vec2d(-10., 0.)));
    plate.holes.emplace_back(hole_polygon(3., 64, Vec2d(10., 0.)));
    const Polygon contour = plate.contour;

    REQUIRE(compensate_circles(plate, constant_params()));
    REQUIRE(plate.holes.size() == 2);
    CHECK_THAT(plate.contour.area(), WithinAbs(contour.area(), 1.));
    for (const Polygon &hole : plate.holes) {
        const double diameter = detected_diameter(hole);
        const bool   small    = std::abs(diameter - 3.3) < 0.01;
        const bool   large    = std::abs(diameter - 6.3) < 0.01;
        CAPTURE(diameter);
        CHECK(small != large);
    }
}

TEST_CASE("Circles at or above the diameter limit are left as they are", "[CircleCompensation]")
{
    ExPolygon disc;
    disc.contour = regular_polygon(10., 128);
    const ExPolygon original = disc;

    CircleCompensationParams params = constant_params();
    params.diameter_limit           = 20.;
    CHECK_FALSE(compensate_circles(disc, params));
    CHECK(disc.contour.points == original.contour.points);
}

TEST_CASE("Holes are left as they are when hole compensation is off", "[CircleCompensation]")
{
    ExPolygon ring;
    ring.contour = regular_polygon(10., 128);
    ring.holes.emplace_back(hole_polygon(4., 128));
    const Polygon hole = ring.holes.front();

    CircleCompensationParams params = constant_params();
    params.compensate_holes         = false;
    REQUIRE(compensate_circles(ring, params));
    CHECK_THAT(detected_diameter(ring.contour), WithinAbs(2. * (10. + 0.05), 0.01));
    CHECK_THAT(detected_diameter(ring.holes.front()), WithinAbs(detected_diameter(hole), 0.001));
}

TEST_CASE("A circle the filter rejects is left as it is", "[CircleCompensation]")
{
    ExPolygon disc;
    disc.contour = regular_polygon(10., 128);
    const ExPolygon original = disc;

    CHECK_FALSE(compensate_circles(disc, constant_params(), [](const Polygon &, coord_t) { return false; }));
    CHECK(disc.contour.points == original.contour.points);
}

TEST_CASE("A hole that would break through a thin wall is left as it is", "[CircleCompensation]")
{
    // A 0.1 mm wall between the hole and the contour; enlarging the hole by 0.15 mm would cut through it.
    ExPolygon thin;
    thin.contour = regular_polygon(5., 128);
    thin.holes.emplace_back(hole_polygon(4.9, 128));
    const ExPolygon original = thin;

    CircleCompensationParams params = constant_params();
    params.contour_offset           = 0.;
    params.contour_min              = 0.;
    params.contour_max              = 0.;
    CHECK_FALSE(compensate_circles(thin, params));
    CHECK(thin.contour.points == original.contour.points);
    REQUIRE(thin.holes.size() == 1);
    CHECK(thin.holes.front().points == original.holes.front().points);
}
