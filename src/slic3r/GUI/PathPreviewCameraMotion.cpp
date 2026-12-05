#include "PathPreviewCameraMotion.hpp"

#include "libslic3r/Geometry.hpp"

#include <algorithm>
#include <cmath>

namespace Slic3r {
namespace GUI {

double PathPreviewCameraMotion::orbit_degrees_per_second(OrbitSpeed speed)
{
    switch (speed) {
    case OrbitSpeed::Slow: return 10.0;
    case OrbitSpeed::Fast: return 40.0;
    default: return 20.0;
    }
}

PathPreviewCameraMotion::Step PathPreviewCameraMotion::step(const Input& in) const
{
    Step step;
    if (in.dt <= 0.0 || in.playback_speed <= 0.0)
        return step;

    if (orbit) {
        const double degrees_per_second = std::min(orbit_degrees_per_second(orbit_speed) * in.playback_speed, MaxOrbitDegreesPerSecond);
        step.azimuth                    = Geometry::deg2rad(degrees_per_second * in.dt);
    }
    if (follow_layer) {
        // Ease towards the layer: the same share of the gap closes in the same time, however the steps fall.
        // Playback speed is already in how fast the layer climbs, so it doesn't scale this.
        step.target_dz = (in.layer_z - in.followed_z) * (1.0 - std::exp(-in.dt / FollowSeconds));
    }
    return step;
}

} // namespace GUI
} // namespace Slic3r
