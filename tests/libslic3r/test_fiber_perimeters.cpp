#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/FiberPerimeters.hpp"
#include "libslic3r/GCode/FiberGCodeCheck.hpp"
#include "libslic3r/GCode/FiberStrandEmitter.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <random>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

Polygon rectangle(double width, double depth, Vec2d center = Vec2d::Zero())
{
    Polygon polygon;
    for (const Vec2d &corner : {Vec2d(-0.5, -0.5), Vec2d(0.5, -0.5), Vec2d(0.5, 0.5), Vec2d(-0.5, 0.5)})
        polygon.points.emplace_back(scaled<coord_t>(Vec2d(center + corner.cwiseProduct(Vec2d(width, depth)))));
    return polygon;
}

Polygon circle(double radius, Vec2d center = Vec2d::Zero(), int corners = 180)
{
    Polygon polygon;
    for (int i = 0; i < corners; ++i)
        polygon.points.emplace_back(scaled<coord_t>(Vec2d(center + radius * Vec2d(std::cos(2. * PI * i / corners), std::sin(2. * PI * i / corners)))));
    return polygon;
}

ExPolygon rounded_box(double size, double radius)
{
    return offset_ex(ExPolygon(rectangle(size - 2. * radius, size - 2. * radius)), scaled<float>(radius), jtRound, scaled<double>(0.005)).front();
}

ExPolygon with_hole(ExPolygon area, Polygon hole)
{
    hole.make_clockwise();
    area.holes.push_back(std::move(hole));
    return area;
}

FiberPerimeterSettings loops(int count)
{
    FiberPerimeterSettings settings;
    settings.loops = count;
    return settings;
}

FiberPerimeters plan(const ExPolygon &area, int count = 1) { return plan_fiber_perimeters({area}, nullptr, loops(count)); }

double mm2(double scaled_area) { return scaled_area * SCALING_FACTOR * SCALING_FACTOR; }

// What every plan has to fulfil: the strands can be laid, stay inside the area and do not run over each other.
void check_plan(const FiberPerimeters &fiber, const ExPolygons &area, bool joined = false)
{
    const FiberPerimeterSettings settings;
    double                       length = 0.;
    for (const Polyline &strand : fiber.strands) {
        REQUIRE(strand.size() > 3);
        // A strand of several loops ends beside its start.
        CHECK((unscale(strand.first_point()) - unscale(strand.last_point())).norm() <= (joined ? 25. : 0.));
        CHECK(unscale<double>(strand.length()) >= settings.strand.min_strand_length());
        length += unscale<double>(strand.length());

        FiberStrand path;
        path.print_z = 1.;
        path.closed  = true;
        for (const Point &point : strand.points)
            path.centerline.push_back(unscale(point));
        std::string gcode = "; LAYER:5 [1.000]\nT0\n" + emit_fiber_strand(path, {}).gcode;
        for (const FiberViolation &violation : check_fiber_gcode(gcode))
            FAIL_CHECK("R" << violation.rule << " line " << violation.line << ": " << violation.text);
    }
    CHECK(diff_ex(fiber.covered, offset_ex(area, scaled<float>(0.05 * settings.line_width + 0.01))).empty());
    // Lines that overlap cover less than their length asks for.
    CHECK(mm2(Slic3r::area(fiber.covered)) >= 0.95 * length * settings.line_width);
}

} // namespace

TEST_CASE("Fiber follows the outline and holes at half its width", "[FiberPerimeters]")
{
    const ExPolygon area = GENERATE(rounded_box(50., 8.), ExPolygon(rectangle(50., 50.)), with_hole(ExPolygon(rectangle(90., 60.)), circle(14.)));
    const FiberPerimeters fiber = plan(area);

    REQUIRE(fiber.strands.size() == area.num_contours());
    check_plan(fiber, {area});
    // On the straight lines nothing is left between the walls and the fiber.
    const ExPolygons rest = diff_ex(ExPolygons{area}, fiber.covered);
    const ExPolygons rim  = intersection_ex(rest, diff_ex(ExPolygons{area}, offset_ex(area, scaled<float>(-0.5))));
    CHECK(mm2(Slic3r::area(rim)) < 25.);
}

TEST_CASE("More loops lie side by side", "[FiberPerimeters]")
{
    const ExPolygon       area  = rounded_box(60., 10.);
    const FiberPerimeters fiber = plan(area, 3);

    REQUIRE(fiber.strands.size() == 3);
    check_plan(fiber, {area});
    for (size_t i = 0; i < 3; ++i) {
        const BoundingBox box = fiber.strands[i].bounding_box();
        CHECK_THAT(unscale<double>(box.size().x()), WithinAbs(60. - 0.8 - 1.6 * double(i), 0.1));
    }
}

TEST_CASE("Loops stop where they no longer fit", "[FiberPerimeters]")
{
    const ExPolygon       area  = rounded_box(30., 5.);
    const FiberPerimeters fiber = plan(area, 20);

    CHECK(fiber.strands.size() > 2);
    CHECK(fiber.strands.size() < 20);
    check_plan(fiber, {area});
}

TEST_CASE("Loops around a hole and along the outline do not overlap", "[FiberPerimeters]")
{
    const ExPolygon       area  = with_hole(ExPolygon(rectangle(60., 60.)), circle(24.));
    const FiberPerimeters fiber = plan(area, 6);

    CHECK(fiber.strands.size() >= 4);
    check_plan(fiber, {area});
}

TEST_CASE("Curves are laid in short chords", "[FiberPerimeters]")
{
    const ExPolygon area = GENERATE(ExPolygon(rectangle(50., 50.)), rounded_box(50., 5.), ExPolygon(circle(20.)), with_hole(ExPolygon(rectangle(90., 60.)), circle(14.)));
    const FiberPerimeters fiber = plan(area, 3);
    REQUIRE(fiber.strands.size() >= 3);

    size_t chords = 0;
    for (const Polyline &strand : fiber.strands) {
        const auto side = [&strand](size_t i) { return Vec2d(unscale(strand.points[i + 1]) - unscale(strand.points[i])); };
        const auto turn = [&side](size_t i) { return std::atan2(cross2(side(i - 1), side(i)), side(i - 1).dot(side(i))); };
        for (size_t i = 1; i + 2 < strand.size(); ++i) {
            const double before = turn(i), after = turn(i + 1);
            // Right angles around the outside of a hole stay sharp.
            if (before * after <= 0. || std::max(std::abs(before), std::abs(after)) > PI / 6.)
                continue;
            ++chords;
            // The vendor's slicer turns 9 or 10 degrees at each joint of a curve.
            CHECK(std::abs(before) < 10.5 * PI / 180.);
            CHECK(std::abs(after) < 10.5 * PI / 180.);
        }
    }
    CHECK(chords > 50);
}

TEST_CASE("Fiber can be laid on smooth curves", "[FiberPerimeters]")
{
    const ExPolygon area = GENERATE(ExPolygon(rectangle(50., 50.)), rounded_box(50., 5.), ExPolygon(circle(20.)), with_hole(ExPolygon(rectangle(90., 60.)), circle(14.)));
    FiberPerimeterSettings settings = loops(3);
    settings.join_loops             = true;
    settings.seam                   = 2;
    const double swinging           = total_length(plan_fiber_perimeters({area}, nullptr, settings).strands);
    settings.strand.smooth_curves   = true;
    const FiberPerimeters fiber     = plan_fiber_perimeters({area}, nullptr, settings);
    CHECK(total_length(fiber.strands) > 0.99 * swinging);
    for (const Polyline &strand : fiber.strands) {
        CHECK(fiber_can_be_laid(strand, true, settings.strand));
        size_t joints = 0;
        for (size_t i = 1; i + 1 < strand.size(); ++i) {
            const Vec2d a = (strand.points[i] - strand.points[i - 1]).cast<double>(), b = (strand.points[i + 1] - strand.points[i]).cast<double>();
            const double turn = std::abs(std::atan2(cross2(a, b), a.dot(b)));
            // Smooth or a sharp corner, nothing in between.
            CHECK((turn < FiberStrandSettings::MAX_SMOOTH_TURN || turn > PI / 3.));
            joints += turn > 0.02 && turn < 0.1;
        }
        CHECK(joints > 60);
    }
}

TEST_CASE("Loops side by side become one strand", "[FiberPerimeters]")
{
    const ExPolygon area = GENERATE(ExPolygon(rectangle(40., 40.)), rounded_box(60., 10.), ExPolygon(circle(25.)));
    const int       count = GENERATE(2, 3);
    FiberPerimeterSettings settings = loops(count);
    const FiberPerimeters  apart    = plan_fiber_perimeters({area}, nullptr, settings);
    REQUIRE(apart.strands.size() == size_t(count));
    settings.join_loops = true;

    std::vector<Vec2d> starts;
    for (settings.seam = 0; settings.seam < 12; ++settings.seam) {
        const FiberPerimeters joined = plan_fiber_perimeters({area}, nullptr, settings);
        INFO("seam " << settings.seam);
        REQUIRE(joined.strands.size() == 1);
        check_plan(joined, {area}, true);
        // Nothing but the few mm beside the change to the next loop is lost.
        CHECK(unscale<double>(joined.strands.front().length()) > unscale<double>(total_length(apart.strands)) - 9. * count);
        CHECK(diff_ex(joined.covered, offset_ex(apart.covered, scaled<float>(0.05))).empty());
        // It begins on the innermost loop and ends on the outermost one.
        const Polyline &strand = joined.strands.front();
const auto away = [](const Point &point, const Polyline &loop) { return unscale<double>(foot_pt(loop.points, point).second.distance_to(point)); };
        CHECK(away(strand.first_point(), apart.strands.back()) < 0.1);
        CHECK(away(strand.last_point(), apart.strands.front()) < 0.1);
        starts.push_back(unscale(strand.first_point()));
        if (starts.size() > 1)
            CHECK((starts.back() - starts[starts.size() - 2]).norm() > 5.);
    }
}

TEST_CASE("Single loops start in another place on each layer", "[FiberPerimeters]")
{
    const ExPolygon        area     = GENERATE(ExPolygon(rectangle(50., 50.)), ExPolygon(circle(20.)));
    FiberPerimeterSettings settings = loops(1);
    settings.join_loops             = true;
    Vec2d previous(1000., 1000.);
    for (settings.seam = 0; settings.seam < 12; ++settings.seam) {
        const FiberPerimeters fiber = plan_fiber_perimeters({area}, nullptr, settings);
        REQUIRE(fiber.strands.size() == 1);
        check_plan(fiber, {area});
        const Vec2d start = unscale(fiber.strands.front().first_point());
        CHECK((start - previous).norm() > 5.);
        previous = start;
    }
}

TEST_CASE("Curved loops without a straight line can be laid", "[FiberPerimeters]")
{
    // Both loops are longer than the shortest strand. The length decides where the cut falls and how the chords come out.
    const double radius  = GENERATE(range(13.6, 30., 0.37));
    const double stretch = GENERATE(1., 1.7);
    Polygon      ellipse = circle(radius);
    for (Point &point : ellipse.points)
        point.x() = coord_t(double(point.x()) * stretch);
    const ExPolygon       area(ellipse);
    const FiberPerimeters fiber = plan(area, 2);
    CHECK(fiber.strands.size() == 2);
    check_plan(fiber, {area});
}

TEST_CASE("Whatever is laid on random shapes can be laid", "[FiberPerimeters]")
{
    std::mt19937                           random(7);
    std::uniform_real_distribution<double> unit(0., 1.);
    size_t                                 strands = 0;
    for (int shape = 0; shape < 150; ++shape) {
        const double size = 12. + 35. * unit(random);
        double       amplitude[5], phase[5];
        for (int k = 0; k < 5; ++k) {
            amplitude[k] = 0.35 * unit(random) / (k + 1);
            phase[k]     = 2. * PI * unit(random);
        }
        const int corners = shape % 3 == 0 ? 9 : 200;
        Polygon   polygon;
        for (int i = 0; i < corners; ++i) {
            const double angle  = 2. * PI * i / corners;
            double       radius = size;
            for (int k = 0; k < 5; ++k)
                radius += size * amplitude[k] * std::cos((k + 2) * angle + phase[k]);
            polygon.points.emplace_back(scaled<coord_t>(Vec2d(radius * std::cos(angle), radius * std::sin(angle))));
        }
        const ExPolygons      area  = union_ex(Polygons{polygon});
        FiberPerimeterSettings settings = loops(3);
        settings.join_loops             = shape % 2 == 0;
        settings.seam                   = settings.join_loops ? shape : -1;
        const FiberPerimeters fiber     = plan_fiber_perimeters(area, nullptr, settings);
        INFO("shape " << shape);
        check_plan(fiber, area, settings.join_loops);
        strands += fiber.strands.size();
    }
    CHECK(strands > 200);
}

TEST_CASE("Shapes that fiber cannot follow stay plastic", "[FiberPerimeters]")
{
    SECTION("a cylinder too small for the shortest strand") { CHECK(plan(ExPolygon(circle(7.5))).strands.empty()); }
    SECTION("a strip narrower than two lines") { CHECK(plan(ExPolygon(rectangle(100., 1.4)), 3).strands.empty()); }
    SECTION("a strip whose ends are too tight") { CHECK(plan(ExPolygon(rectangle(100., 3.)), 3).strands.empty()); }
    SECTION("a sharp wedge") { CHECK(plan(ExPolygon(Polygon({{0, 0}, {scaled<coord_t>(100.), 0}, {0, scaled<coord_t>(8.)}}))).strands.empty()); }
    SECTION("nothing") { CHECK(plan_fiber_perimeters({}, nullptr, loops(1)).strands.empty()); }
}

TEST_CASE("Fiber is laid only on top of plastic", "[FiberPerimeters]")
{
    const ExPolygon  area(rectangle(50., 50.));
    const ExPolygons same{area};
    const ExPolygons smaller{ExPolygon(rectangle(48., 50.))};
    CHECK(plan_fiber_perimeters({area}, &same, loops(1)).strands.size() == 1);
    CHECK(plan_fiber_perimeters({area}, &smaller, loops(1)).strands.empty());
}

TEST_CASE("The same area gives the same strands", "[FiberPerimeters]")
{
    const ExPolygon       area = with_hole(rounded_box(70., 9.), circle(16.));
    const FiberPerimeters a = plan(area, 3), b = plan(area, 3);
    REQUIRE(a.strands.size() == b.strands.size());
    for (size_t i = 0; i < a.strands.size(); ++i)
        CHECK(a.strands[i].points == b.strands[i].points);
}

TEST_CASE("Plastic fills what the fiber leaves", "[FiberPerimeters]")
{
    const ExPolygon       area  = rounded_box(50., 8.);
    const FiberPerimeters fiber = plan(area, 2);
    const ExPolygons      rest  = without_fiber({area}, fiber.covered);
    CHECK(intersection_ex(rest, offset_ex(fiber.covered, scaled<float>(-0.01))).empty());
    CHECK_THAT(mm2(Slic3r::area(rest) + Slic3r::area(fiber.covered)), WithinAbs(mm2(area.area()), 5.));
}
