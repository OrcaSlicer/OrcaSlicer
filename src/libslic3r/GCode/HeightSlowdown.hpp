#pragma once

#include <optional>

namespace Slic3r {

// Slow down by height (enable_height_slowdown), following Bambu Studio: the highest speed and
// acceleration a path may print with at a given height, so that tall, thin parts wobble less.
struct HeightSlowdownLimits
{
    double speed;        // mm/s
    double acceleration; // mm/s²
};

// The limits at print height `z`: nothing below `start_height` or when the range is empty, the
// end values at and above `end_height`, and a linear blend of the start and end values between.
inline std::optional<HeightSlowdownLimits> height_slowdown_limits(double z, double start_height, double end_height,
                                                                  double start_speed, double end_speed,
                                                                  double start_acc, double end_acc)
{
    if (start_height >= end_height || z < start_height)
        return std::nullopt;
    if (z >= end_height)
        return HeightSlowdownLimits{ end_speed, end_acc };
    const double t = (z - start_height) / (end_height - start_height);
    return HeightSlowdownLimits{ start_speed + t * (end_speed - start_speed), start_acc + t * (end_acc - start_acc) };
}

} // namespace Slic3r
