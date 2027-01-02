#pragma once

#include "ExPolygon.hpp"
#include "Point.hpp"
#include "Polygon.hpp"
#include "libslic3r.h"

#include <functional>

namespace Slic3r {

class PrintConfig;
class PrintObjectConfig;
class PrintRegionConfig;

// Automatic size compensation of circular contours and holes, following Bambu Studio's
// "enable_circle_compensation". A printed circle comes out a little off its nominal size, by an amount
// that depends on its diameter, the filament and the wall speed. Each detected circle is offset radially by
//     coef_1 * speed + coef_2 * diameter + coef_3
// clamped to the filament's [limit_min, limit_max]. Positive values grow a contour and enlarge a hole.
struct CircleCompensationParams
{
    // Wall speed (mm/s) fed into the speed term.
    double speed { 0. };

    double contour_speed_coef { 0. };    // mm of offset per mm/s
    double contour_diameter_coef { 0. }; // mm of offset per mm of diameter
    double contour_offset { 0. };        // mm
    double contour_min { 0. };           // mm
    double contour_max { 0. };           // mm

    double hole_speed_coef { 0. };
    double hole_diameter_coef { 0. };
    double hole_offset { 0. };
    double hole_min { 0. };
    double hole_max { 0. };

    // Only circles smaller than this diameter (mm) are compensated.
    double diameter_limit { 0. };
    // User offset in mm of diameter. Positive shrinks contours and enlarges holes, as in Bambu Studio.
    double manual_offset { 0. };
    // False when the holes are left to another feature (hole_to_polyhole).
    bool   compensate_holes { true };

    // Reads the coefficients of the filament printing the region's outer wall.
    static CircleCompensationParams from_config(const PrintConfig &print_config, const PrintObjectConfig &object_config, const PrintRegionConfig &region_config);
};

// True if the polygon is close enough to a circle to be compensated. diameter is returned scaled.
// Regular polygons with few sides (hexagonal or octagonal nut traps, polyholes) are rejected.
bool   detect_circle(const Polygon &polygon, Point &center, double &diameter);

// Radial offset in mm of a circular contour of the given diameter (mm). Positive grows the contour.
double circle_contour_offset(const CircleCompensationParams &params, double diameter);
// Radial offset in mm of a circular hole of the given diameter (mm). Positive enlarges the hole.
double circle_hole_offset(const CircleCompensationParams &params, double diameter);

// Asked before a circle is moved by radial_offset (scaled, signed as above); returning false keeps it.
using CircleCompensationFilter = std::function<bool(const Polygon &circle, coord_t radial_offset)>;

// Offsets the circular contour and holes of the expolygon. The expolygon is left untouched if the result
// would not be a single island with the same number of holes. Returns true if the expolygon changed.
bool   compensate_circles(ExPolygon &expolygon, const CircleCompensationParams &params, const CircleCompensationFilter &filter = nullptr);

} // namespace Slic3r
