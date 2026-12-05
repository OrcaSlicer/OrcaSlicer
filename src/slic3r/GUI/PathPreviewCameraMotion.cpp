#include "PathPreviewCameraMotion.hpp"

#include "libslic3r/Geometry.hpp"

#include <algorithm>
#include <cmath>

namespace Slic3r {
namespace GUI {

double PathPreviewCameraMotion::orbit_preset(Speed speed)
{
    switch (speed) {
    case Speed::Slow: return 10.0;
    case Speed::Fast: return 40.0;
    default: return 20.0;
    }
}

double PathPreviewCameraMotion::orbit_degrees_per_second() const
{
    return orbit_speed == Speed::Custom ? std::clamp(orbit_custom, MinCustomDegreesPerSecond, MaxOrbitDegreesPerSecond) :
                                          orbit_preset(orbit_speed);
}

double PathPreviewCameraMotion::tilt_preset(Speed speed)
{
    switch (speed) {
    case Speed::Slow: return 2.5;
    case Speed::Fast: return 10.0;
    default: return 5.0;
    }
}

double PathPreviewCameraMotion::tilt_degrees_per_second() const
{
    return tilt_speed == Speed::Custom ? std::clamp(tilt_custom, MinCustomDegreesPerSecond, MaxTiltDegreesPerSecond) :
                                         tilt_preset(tilt_speed);
}

PathPreviewCameraMotion::Step PathPreviewCameraMotion::step(const Input& in) const
{
    Step step;
    if (in.dt <= 0.0 || in.playback_speed <= 0.0)
        return step;

    if (orbit) {
        const double degrees_per_second = std::min(orbit_degrees_per_second() * in.playback_speed, MaxOrbitDegreesPerSecond);
        step.azimuth                    = Geometry::deg2rad(degrees_per_second * in.dt);
    }
    if (follow_layer) {
        // Ease towards the layer: the same share of the gap closes in the same time, however the steps fall.
        // Playback speed is already in how fast the layer climbs, so it doesn't scale this.
        step.target_dz = (in.layer_z - in.followed_z) * (1.0 - std::exp(-in.dt / FollowSeconds));
    }
    if (tilt != Tilt::Off) {
        const double degrees = std::min(tilt_degrees_per_second() * in.playback_speed, MaxTiltDegreesPerSecond) * in.dt;
        // Up to the limit and no further; an angle already past it stays where the user put it.
        const double change = tilt == Tilt::Up ? std::clamp(MaxZenith - in.zenith, 0.0, degrees) :
                                                 -std::clamp(in.zenith - MinZenith, 0.0, degrees);
        step.zenith = Geometry::deg2rad(change);
    }
    return step;
}

} // namespace GUI
} // namespace Slic3r
