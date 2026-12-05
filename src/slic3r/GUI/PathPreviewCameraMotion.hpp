#pragma once

namespace Slic3r {
namespace GUI {

// How the preview's camera moves while toolpaths play back, and by how much on each step of playback.
//
// Every motion is off by default and switched on by itself, so each one is a separate option with its own
// rules here. This class only works out the motion; PathPreviewPlayer applies it to the camera on each
// playback step, so the rules can be tested without a camera.
class PathPreviewCameraMotion
{
public:
    // How fast the camera orbits at 1x playback speed.
    enum class OrbitSpeed { Slow, Normal, Fast };
    static double orbit_degrees_per_second(OrbitSpeed speed);
    // Faster playback orbits faster, but never beyond this, so fast playback doesn't spin the view.
    static constexpr double MaxOrbitDegreesPerSecond = 90.0;

    // Turns the camera around the vertical axis through what it looks at.
    bool       orbit       = false;
    OrbitSpeed orbit_speed = OrbitSpeed::Normal;

    bool any() const { return orbit; }

    // What a playback step knows. Each motion reads only what it needs, so a new motion adds its inputs here
    // without changing how the others are called.
    struct Input
    {
        double dt             = 0.0; // seconds the step took
        double playback_speed = 1.0; // 1 for 1x
    };

    // What one playback step moves the camera by.
    struct Step
    {
        // Radians around the vertical axis, counter-clockwise seen from above.
        double azimuth = 0.0;
    };
    Step step(const Input& in) const;
};

} // namespace GUI
} // namespace Slic3r
