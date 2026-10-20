#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cmath>
#include <optional>
#include <tuple>
#include <vector>

#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"

namespace Slic3r::PurgeIntoInnerWalls {

// Grown purge walls taper downward so spikes in purge volume don't mean we
// print in midair.
template<typename T>
inline T tapered_rings(T rings, T layers_between)
{
    return rings > layers_between ? rings - layers_between : T(0);
}

template<typename Extruders, typename F>
inline void for_each_toolchange(const Extruders &extruders, int &previous, F &&fn)
{
    for (const unsigned int filament : extruders) {
        if (previous >= 0 && filament != (unsigned int) previous)
            fn((unsigned int) previous, filament);
        previous = (int) filament;
    }
}

template<typename Volume, typename Extruders, typename VolumeAt>
inline Volume purge_demand(const Extruders &extruders, int &previous, VolumeAt &&volume_at)
{
    Volume demand = Volume(0);
    for_each_toolchange(extruders, previous, [&demand, &volume_at](unsigned int from, unsigned int to) {
        demand += volume_at(from, to);
    });
    return demand;
}

inline std::optional<Point> seam_point(const Points &polygon, double fraction,
                                       const std::vector<bool> &preferred_edges = {})
{
    if (polygon.size() < 2 || !std::isfinite(fraction))
        return std::nullopt;
    if (!preferred_edges.empty() && preferred_edges.size() != polygon.size())
        return std::nullopt;
    double perimeter = 0., preferred_perimeter = 0.;
    for (size_t i = 0; i < polygon.size(); ++i) {
        const double length = (polygon[(i + 1) % polygon.size()].cast<double>() - polygon[i].cast<double>()).norm();
        perimeter += length;
        if (!preferred_edges.empty() && preferred_edges[i])
            preferred_perimeter += length;
    }
    if (perimeter <= 0.)
        return std::nullopt;

    const bool use_preferred = preferred_perimeter > 0.;
    double distance = std::clamp(fraction, 0., 1.) * (use_preferred ? preferred_perimeter : perimeter);
    Point last_point = polygon.front();
    for (size_t i = 0; i < polygon.size(); ++i) {
        if (use_preferred && !preferred_edges[i])
            continue;
        const Vec2d edge = polygon[(i + 1) % polygon.size()].cast<double>() - polygon[i].cast<double>();
        const double length = edge.norm();
        if (length <= 0.)
            continue;
        last_point = polygon[(i + 1) % polygon.size()];
        if (distance <= length)
            return Point((polygon[i].cast<double>() + edge * (distance / length)).cast<coord_t>());
        distance -= length;
    }
    return last_point;
}

inline bool in_top_or_bottom_shell(size_t layer_idx, size_t layer_count,
                                   int top_shell_layers, int bottom_shell_layers)
{
    if (layer_count == 0)
        return false;
    const size_t bottom = bottom_shell_layers > 0
        ? std::min<size_t>(size_t(bottom_shell_layers), layer_count) : size_t(0);
    const size_t top = top_shell_layers > 0
        ? std::min<size_t>(size_t(top_shell_layers), layer_count) : size_t(0);
    return layer_idx < bottom || layer_idx >= layer_count - top;
}

inline auto wall_tier(bool preferred, bool matches_purge_color)
{
    return std::make_tuple(preferred, matches_purge_color);
}

inline auto wall_depth_priority(int inset_idx, bool existing)
{
    return std::make_tuple(inset_idx, existing);
}

inline bool wall_before(bool a_matches_purge_color, int a_inset, bool a_existing, float a_volume,
                        bool b_matches_purge_color, int b_inset, bool b_existing, float b_volume)
{
    if (a_matches_purge_color != b_matches_purge_color)
        return a_matches_purge_color;
    const auto a_depth = wall_depth_priority(a_inset, a_existing);
    const auto b_depth = wall_depth_priority(b_inset, b_existing);
    return a_depth != b_depth ? a_depth > b_depth : a_volume < b_volume;
}

inline double limit_speed(double speed, double target_speed, size_t wall_index,
                          double flush_volumetric_speed, double mm3_per_mm)
{
    constexpr std::array<double, 4> ramp{0.33, 0.375, 0.458, 0.875};
    const double ramp_speed = wall_index < ramp.size()
        ? target_speed * ramp[wall_index]
        : std::min(target_speed, 0.875 * target_speed + double(wall_index - 3) * (50. / 60.));
    speed = std::min(speed, ramp_speed);
    if (flush_volumetric_speed > 0. && mm3_per_mm > 0.)
        speed = std::min(speed, flush_volumetric_speed / mm3_per_mm);
    return speed;
}

} // namespace Slic3r::PurgeIntoInnerWalls
