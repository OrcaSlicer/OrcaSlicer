#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/ArcFitter.hpp"
#include "libslic3r/Circle.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

using namespace Slic3r;

namespace {

// How far a point lies from an arc, in scaled units: from its circle beside the arc, from its nearer end elsewhere.
double distance_to_arc(const Point &point, const ArcSegment &fitted)
{
    // The angle of an arc turned round while it was fitted is that of the other way round: made again, it has its own.
    const ArcSegment arc(fitted.center, fitted.radius, fitted.start_point, fitted.end_point, fitted.direction);
    if (arc.is_point_inside(point))
        return std::abs((point - arc.center).cast<double>().norm() - arc.radius);
    return std::min((point - arc.start_point).cast<double>().norm(), (point - arc.end_point).cast<double>().norm());
}

} // namespace

// This path goes clockwise round a little less than half a circle, and runs back a little at its end. That makes it
// longer than the arc by more than the length may differ, and as long as the arc of the other way round.
TEST_CASE("Arcs fitted to a path running back at its end go round as the path does", "[ArcFitter][Regression]")
{
    const std::vector<Vec2d> path_mm = {
        {0.0000, 0.0000}, {-0.0475, 0.0306}, {-0.0582, 0.0398}, {-0.1170, 0.1076}, {-0.1246, 0.1195},
        {-0.1619, 0.2011}, {-0.1659, 0.2147}, {-0.1787, 0.3035}, {-0.1787, 0.3177}, {-0.1659, 0.4065},
        {-0.1619, 0.4201}, {-0.1246, 0.5017}, {-0.1170, 0.5136}, {-0.0582, 0.5814}, {-0.0475, 0.5907},
        {0.0279, 0.6392}, {0.0408, 0.6451}, {0.1269, 0.6703}, {0.1409, 0.6724}, {0.1509, 0.6724},
        {0.2102, 0.6898}, {0.2242, 0.6918}, {0.3139, 0.6918}, {0.3279, 0.6898}, {0.3939, 0.6704},
        {0.3941, 0.6693}, {0.3887, 0.6569}, {0.3727, 0.6391}
    };
    Points path;
    for (const Vec2d &point : path_mm)
        path.emplace_back(Point::new_scale(point.x(), point.y()));
    const double tolerance = scale_(0.0375);

    std::vector<PathFittingData> parts;
    ArcFitter::do_arc_fitting(path, parts, tolerance);

    size_t arcs = 0;
    for (const PathFittingData &part : parts) {
        if (part.path_type == EMovePathType::Linear_move)
            continue;
        ++ arcs;
        CHECK(part.path_type == EMovePathType::Arc_move_cw);
        for (size_t i = part.start_point_index; i <= part.end_point_index; ++ i) {
            CAPTURE(part.start_point_index, part.end_point_index, i);
            CHECK(distance_to_arc(path[i], part.arc_data) <= tolerance);
        }
    }
    CHECK(arcs > 0);
}

// The middle point of this path, which tells the way round first, lies a little behind its start, where the path starts
// with small steps back and forth. The length tells that the arc goes the other way.
TEST_CASE("An arc is turned round where the middle of its path lies just behind its start", "[ArcFitter]")
{
    const double radius = 1.;
    Points       path;
    for (const double degrees : {0., -0.1, -0.2, -0.3, -0.4, -0.5, -0.6, -0.4, -0.2, 20., 40., 60., 80., 100.}) {
        const double angle = degrees * PI / 180.;
        path.emplace_back(Point::new_scale(radius * std::cos(angle), radius * std::sin(angle)));
    }

    ArcSegment arc;
    REQUIRE(ArcSegment::try_create_arc(path, arc, Polyline(path).length(), DEFAULT_SCALED_MAX_RADIUS, scale_(0.05)));

    CHECK(arc.direction == ArcDirection::Arc_Dir_CCW);
    CHECK_THAT(unscaled(arc.length), Catch::Matchers::WithinAbs(radius * 100. * PI / 180., 0.01));
    for (const Point &point : path)
        CHECK(distance_to_arc(point, arc) <= scale_(0.05));
}
