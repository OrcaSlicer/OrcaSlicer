#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/FiberInfill.hpp"
#include "libslic3r/FiberPerimeters.hpp"
#include "libslic3r/GCode/FiberGCodeCheck.hpp"
#include "libslic3r/GCode/FiberStrandEmitter.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/libslic3r.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

using namespace Slic3r;

namespace {

using Pattern = FiberInfillStep::Pattern;

ExPolygon box(double x, double y) { return ExPolygon(Polygon{Point::new_scale(0, 0), Point::new_scale(x, 0), Point::new_scale(x, y), Point::new_scale(0, y)}); }

Polygon circle(double radius, const Vec2d &center)
{
    Polygon out;
    for (int i = 0; i < 180; ++i)
        out.points.push_back(Point::new_scale(center.x() + radius * std::cos(i * PI / 90.), center.y() + radius * std::sin(i * PI / 90.)));
    return out;
}

FiberInfillSettings infill(Pattern pattern, double angle = 0., bool smooth = false)
{
    FiberInfillSettings settings;
    settings.step           = {pattern, angle, false};
    settings.overlap        = 0.12;
    settings.layout.seam    = 3;
    settings.layout.strand.matrix_ratio  = 0.04;
    settings.layout.strand.smooth_curves = smooth;
    return settings;
}

double mm2(const ExPolygons &expolygons) { return area(expolygons) * SCALING_FACTOR * SCALING_FACTOR; }

std::string gcode_of(const Polyline &line, bool closed, const FiberStrandSettings &settings)
{
    FiberStrand strand;
    strand.print_z = 1.;
    strand.closed  = closed;
    for (const Point &point : line.points)
        strand.centerline.emplace_back(unscale(point));
    return emit_fiber_strand(strand, settings).gcode;
}

// Every strand can be laid, stays inside up to the overlap and keeps clear of the others.
void check(const FiberInfill &fiber, const ExPolygons &area, const FiberInfillSettings &settings)
{
    ExPolygons   all;
    double       sum  = 0.;
    const auto   add  = [&](const Polyline &line, bool closed) {
        for (const FiberViolation &violation : check_fiber_gcode(gcode_of(line, closed, settings.layout.strand)))
            if (violation.rule == 4 || violation.rule == 6 || violation.rule == 8 || violation.rule == 9)
                FAIL_CHECK("R" << violation.rule << ": " << violation.text);
        CHECK(unscale<double>(line.length()) > settings.layout.strand.min_strand_length());
        const ExPolygons covered = area_around(line, scale_(0.5 * settings.layout.line_width));
        sum += mm2(covered);
        append(all, covered);
    };
    for (const Polyline &line : fiber.spirals)
        add(line, true);
    for (const Polyline &line : fiber.lines)
        add(line, false);
    CHECK(mm2(diff_ex(all, offset_ex(area, scaled<float>(settings.overlap + 0.2)))) < 0.01);
    // No fiber on fiber.
    CHECK(mm2(union_ex(all)) >= 0.985 * sum);
    CHECK(mm2(diff_ex(union_ex(all), offset_ex(fiber.covered, scaled<float>(0.02)))) < 0.01);
}

} // namespace

TEST_CASE("The sequence of fiber infill is read strictly", "[FiberInfill]")
{
    const auto steps = parse_fiber_infill_sequence("spiral, grid 0,spiral reversed,  grid 90 , lines -45.5, lines, none");
    REQUIRE(steps);
    CHECK(*steps == std::vector<FiberInfillStep>{{Pattern::Spiral, 0., false}, {Pattern::Grid, 0., false}, {Pattern::Spiral, 0., true},
                                                 {Pattern::Grid, 90., false}, {Pattern::Lines, -45.5, false}, {Pattern::Lines, 0., false}, {}});
    for (const char *text : {"", " ", "spiral,", "spiral,,grid", "grid x", "grid 9x", "lines 0 0", "none 3", "spiral 90", "Spirale", "grid nan", "spiral; grid"}) {
        INFO(text);
        CHECK(!parse_fiber_infill_sequence(text));
    }
}

TEST_CASE("Lines of fiber end in the border and lie side by side", "[FiberInfill]")
{
    const double              angle    = GENERATE(0., 90., 45.);
    const FiberInfillSettings settings = infill(Pattern::Lines, angle);
    const ExPolygons          area{box(120., 100.)};
    const FiberInfill         fiber = plan_fiber_infill(area, area, settings);
    CHECK(fiber.spirals.empty());
    check(fiber, area, settings);
    CHECK(fiber.lines.size() > 80);
    size_t straight = 0;
    for (const Polyline &line : fiber.lines) {
        if (line.size() != 2)
            continue;
        ++straight;
        const Vec2d along = (line.last_point() - line.first_point()).cast<double>().normalized();
        CHECK(std::abs(cross2(along, Vec2d(std::cos(angle * PI / 180.), std::sin(angle * PI / 180.)))) < 1e-4);
        // Both ends reach over the border by the overlap, and no further.
        for (const Point &end : {line.first_point(), line.last_point()}) {
            if (angle != 45.)
                CHECK_FALSE(area.front().contains(end));
            CHECK(unscale<double>(area.front().contour.point_projection(end).distance_to(end)) < 0.121);
        }
    }
    CHECK(straight > 80);
    if (angle != 45.)
        CHECK(mm2(fiber.covered) > 0.98 * 120. * 100.);
}

TEST_CASE("Half the density leaves every other line out", "[FiberInfill]")
{
    FiberInfillSettings settings = infill(Pattern::Lines);
    const ExPolygons    area{box(100., 80.)};
    const size_t        full = plan_fiber_infill(area, area, settings).lines.size();
    settings.spacing         = 1.6;
    const FiberInfill fiber  = plan_fiber_infill(area, area, settings);
    check(fiber, area, settings);
    CHECK(std::abs(int(full) - 2 * int(fiber.lines.size())) <= 1);
}

TEST_CASE("Lines too short to be cut become one strand with wide turns", "[FiberInfill]")
{
    const FiberInfillSettings settings = infill(Pattern::Lines);
    const ExPolygons          area{box(40., 40.)};
    const FiberInfill         fiber = plan_fiber_infill(area, area, settings);
    check(fiber, area, settings);
    REQUIRE(fiber.lines.size() == 1);
    CHECK(fiber.lines.front().size() > 20);
}

TEST_CASE("A grid is one strand", "[FiberInfill]")
{
    const double              angle    = GENERATE(0., 90.);
    const FiberInfillSettings settings = infill(Pattern::Grid, angle, GENERATE(false, true));
    const ExPolygons          area{box(100., 60.)};
    const FiberInfill         fiber = plan_fiber_infill(area, area, settings);
    check(fiber, area, settings);
    REQUIRE(fiber.lines.size() == 1);
    // Rows 10 mm apart, twice the corner radius.
    CHECK(unscale<double>(fiber.lines.front().length()) > 0.75 * 100. * 60. / 10.);
}

TEST_CASE("A spiral is one strand and can be wound both ways", "[FiberInfill]")
{
    const bool          reversed = GENERATE(false, true);
    const double        spacing  = GENERATE(0.8, 2.);
    FiberInfillSettings settings = infill(Pattern::Spiral);
    settings.step.reversed       = reversed;
    settings.spacing             = spacing;
    settings.layout.strand.smooth_curves = GENERATE(false, true);
    const ExPolygons  area{GENERATE(box(80., 60.), ExPolygon(circle(35., Vec2d(3., 7.))))};
    const FiberInfill fiber = plan_fiber_infill(area, area, settings);
    INFO("reversed " << reversed << " spacing " << spacing);
    check(fiber, area, settings);
    CHECK(fiber.lines.empty());
    REQUIRE(fiber.spirals.size() == 1);
    const Points &points = fiber.spirals.front().points;
    double        turned = 0.;
    for (size_t i = 1; i + 1 < points.size(); ++i) {
        const Vec2d a = (points[i] - points[i - 1]).cast<double>(), b = (points[i + 1] - points[i]).cast<double>();
        turned += std::atan2(cross2(a, b), a.dot(b));
    }
    CHECK((turned < 0.) == reversed);
    CHECK(std::abs(turned) > 2. * PI * 10.);
    if (spacing < 1.)
        CHECK(mm2(fiber.covered) > 0.9 * mm2(area));
}

TEST_CASE("Each part of an area that falls apart gets a spiral", "[FiberInfill]")
{
    // Two squares with a neck between them that only the first loops fit through.
    const ExPolygons          area = union_ex(ExPolygons{box(50., 50.), ExPolygon(Polygon{Point::new_scale(45, 21), Point::new_scale(65, 21), Point::new_scale(65, 29), Point::new_scale(45, 29)}),
                                                         ExPolygon(Polygon{Point::new_scale(60, 0), Point::new_scale(110, 0), Point::new_scale(110, 50), Point::new_scale(60, 50)})});
    const FiberInfillSettings settings = infill(Pattern::Spiral);
    const FiberInfill         fiber    = plan_fiber_infill(area, area, settings);
    check(fiber, area, settings);
    REQUIRE(fiber.spirals.size() >= 2);
    CHECK(mm2(fiber.covered) > 0.75 * mm2(area));
}

TEST_CASE("Fiber infill keeps out of holes and off what does not support it", "[FiberInfill]")
{
    const Pattern pattern = GENERATE(Pattern::Lines, Pattern::Grid, Pattern::Spiral);
    ExPolygon     plate   = box(130., 110.);
    Polygon       hole    = circle(12., Vec2d(60., 50.));
    hole.reverse();
    plate.holes.push_back(hole);
    const FiberInfillSettings settings = infill(pattern, 30.);
    check(plan_fiber_infill({plate}, {plate}, settings), {plate}, settings);
    const ExPolygons half{box(130., 60.)};
    check(plan_fiber_infill({plate}, half, settings), intersection_ex(ExPolygons{plate}, half), settings);
    CHECK(plan_fiber_infill({plate}, {}, settings).covered.empty());
}

TEST_CASE("Fiber infill of random shapes can be laid", "[FiberInfill]")
{
    std::mt19937                           random(7);
    std::uniform_real_distribution<double> radius(20., 60.);
    for (int shape = 0; shape < 24; ++shape) {
        Polygon outline;
        for (int i = 0; i < 12; ++i) {
            const double r = radius(random);
            outline.points.push_back(Point::new_scale(r * std::cos(i * PI / 6.), r * std::sin(i * PI / 6.)));
        }
        const ExPolygons    area{ExPolygon(outline)};
        FiberInfillSettings settings = infill(std::array{Pattern::Lines, Pattern::Grid, Pattern::Spiral}[shape % 3], shape * 17., shape % 5 < 2);
        settings.step.reversed       = shape % 2 == 1;
        settings.spacing             = shape % 4 == 3 ? 1.6 : 0.8;
        INFO("shape " << shape);
        check(plan_fiber_infill(area, area, settings), area, settings);
    }
}
