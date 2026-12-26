#include "CircleCompensation.hpp"

#include "ClipperUtils.hpp"
#include "ExPolygon.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "PrintConfig.hpp"
#include "libslic3r.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>
#include <vector>

namespace Slic3r {

// Detection tolerances of Bambu Studio: every vertex within 0.5 mm of the mean radius, and a radius
// variance below 5 * (0.01 mm)^2.
static constexpr double CircleMaxDeviation = 0.5;
static constexpr double CircleMaxVariance  = 5. * 0.01 * 0.01;
static constexpr size_t CircleMinPoints    = 8;
// Orca: an edge may not be longer than a side of a regular 12-gon of the same radius. Vertices of a regular
// polygon are all equidistant from its center, so without this check hexagonal and octagonal holes once
// simplified to their corners would pass as circles.
static constexpr double CircleMinSegments  = 12.;

CircleCompensationParams CircleCompensationParams::from_config(const PrintConfig &print_config, const PrintObjectConfig &object_config, const PrintRegionConfig &region_config)
{
    // Filament ids are 1-based.
    const size_t idx = size_t(std::max(0, region_config.outer_wall_filament_id.value - 1));

    CircleCompensationParams params;
    params.speed                 = print_config.circle_compensation_speed.get_at(idx);
    params.contour_speed_coef    = print_config.counter_coef_1.get_at(idx);
    params.contour_diameter_coef = print_config.counter_coef_2.get_at(idx);
    params.contour_offset        = print_config.counter_coef_3.get_at(idx);
    params.contour_min           = print_config.counter_limit_min.get_at(idx);
    params.contour_max           = print_config.counter_limit_max.get_at(idx);
    params.hole_speed_coef       = print_config.hole_coef_1.get_at(idx);
    params.hole_diameter_coef    = print_config.hole_coef_2.get_at(idx);
    params.hole_offset           = print_config.hole_coef_3.get_at(idx);
    params.hole_min              = print_config.hole_limit_min.get_at(idx);
    params.hole_max              = print_config.hole_limit_max.get_at(idx);
    params.diameter_limit        = print_config.diameter_limit.get_at(idx);
    params.manual_offset         = object_config.circle_compensation_manual_offset.value;
    // Polyholes are sized from the hole they replace; enlarging the hole first would compensate it twice.
    params.compensate_holes      = !region_config.hole_to_polyhole.value;
    return params;
}

bool detect_circle(const Polygon &polygon, Point &center, double &diameter)
{
    const Points &pts = polygon.points;
    if (pts.size() < CircleMinPoints)
        return false;

    center = polygon.centroid();
    std::vector<double> distances;
    distances.reserve(pts.size());
    for (const Point &pt : pts)
        distances.push_back((pt - center).cast<double>().norm());

    const auto [min_it, max_it] = std::minmax_element(distances.begin(), distances.end());
    if (*max_it - *min_it > scaled<double>(CircleMaxDeviation))
        return false;

    double avg = 0.;
    for (double d : distances)
        avg += d;
    avg /= double(distances.size());
    double variance = 0.;
    for (double d : distances)
        variance += (d - avg) * (d - avg);
    variance /= double(distances.size());
    if (variance > scaled<double>(scaled<double>(CircleMaxVariance)))
        return false;

    const double max_edge = 2. * avg * std::sin(PI / CircleMinSegments) * 1.01;
    for (size_t i = 0; i < pts.size(); ++i)
        if ((pts[(i + 1) % pts.size()] - pts[i]).cast<double>().norm() > max_edge)
            return false;

    diameter = 2. * avg;
    return true;
}

double circle_contour_offset(const CircleCompensationParams &params, double diameter)
{
    const double offset = params.contour_speed_coef * params.speed + params.contour_diameter_coef * diameter + params.contour_offset;
    // Clamp with min/max rather than std::clamp, which is undefined for an inverted range in a user profile.
    return std::min(std::max(offset, params.contour_min), params.contour_max) - params.manual_offset / 2.;
}

double circle_hole_offset(const CircleCompensationParams &params, double diameter)
{
    const double offset = params.hole_speed_coef * params.speed + params.hole_diameter_coef * diameter + params.hole_offset;
    return std::min(std::max(offset, params.hole_min), params.hole_max) + params.manual_offset / 2.;
}

bool compensate_circles(ExPolygon &expolygon, const CircleCompensationParams &params, const CircleCompensationFilter &filter)
{
    // The detected diameter of a polygon inscribed in a circle of exactly the limit comes out a hair under it,
    // so compare with a tolerance to leave a circle at the limit alone.
    auto below_limit = [&params](double diameter_mm) { return diameter_mm < params.diameter_limit - EPSILON; };
    ExPolygon out     = expolygon;
    bool      changed = false;
    Point     center;
    double    diameter = 0.;

    // offset() grows the area of a CCW contour and the material around a CW hole for a positive delta,
    // hence the sign flip for holes.
    auto offset_circle = [&](Polygon &circle, double radial_offset, float delta) {
        const coord_t radial_offset_scaled = coord_t(scale_(radial_offset));
        if (radial_offset_scaled == 0 || (filter && !filter(circle, radial_offset_scaled)))
            return;
        Polygons result = offset(circle, delta);
        if (result.size() == 1) {
            circle  = std::move(result.front());
            changed = true;
        }
    };

    if (detect_circle(out.contour, center, diameter) && below_limit(unscale<double>(diameter))) {
        const double radial_offset = circle_contour_offset(params, unscale<double>(diameter));
        offset_circle(out.contour, radial_offset, float(scale_(radial_offset)));
    }
    if (params.compensate_holes)
        for (Polygon &hole : out.holes)
            if (detect_circle(hole, center, diameter) && below_limit(unscale<double>(diameter))) {
                const double radial_offset = circle_hole_offset(params, unscale<double>(diameter));
                offset_circle(hole, radial_offset, -float(scale_(radial_offset)));
            }

    if (!changed)
        return false;

    // On a thin wall a grown hole may reach the contour or another hole, or a shrunk contour may swallow a hole.
    Polygons holes = out.holes;
    for (Polygon &hole : holes)
        hole.make_counter_clockwise();
    ExPolygons validated = diff_ex(Polygons { out.contour }, holes);
    if (validated.size() != 1 || validated.front().holes.size() != expolygon.holes.size())
        return false;

    expolygon = std::move(validated.front());
    return true;
}

} // namespace Slic3r
