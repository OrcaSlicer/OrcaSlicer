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
    // How fast a motion goes at 1x playback speed: one of its presets, or a rate the user sets.
    enum class Speed { Slow, Normal, Fast, Custom };
    // A custom rate is at least this, in degrees per second, and at most the motion's own maximum.
    static constexpr double MinCustomDegreesPerSecond = 1.0;

    // Turns the camera around the vertical axis through what it looks at.
    bool   orbit        = false;
    Speed  orbit_speed  = Speed::Normal;
    double orbit_custom = 20.0; // degrees per second at 1x, when orbit_speed is Custom
    static double orbit_preset(Speed speed);
    double        orbit_degrees_per_second() const;
    // Faster playback orbits faster, but never beyond this, so fast playback doesn't spin the view.
    static constexpr double MaxOrbitDegreesPerSecond = 90.0;

    // Raises and lowers the camera with the layer being shown, so it keeps up with the print as it builds.
    // It follows the layer's climb, not its height: what the camera looks at is a point on its line of
    // sight, not on the print, so the view the user framed is kept and carried up with the layers.
    bool follow_layer = false;
    // How quickly the camera catches up with a new layer: it covers about two thirds of the way in this time,
    // so stepping a layer at a time glides instead of jumping.
    static constexpr double FollowSeconds = 0.3;

    // Raises or lowers the viewing angle: up looks down on the print from above, down looks at it from the side.
    enum class Tilt { Off, Up, Down };
    Tilt   tilt        = Tilt::Off;
    Speed  tilt_speed  = Speed::Normal;
    double tilt_custom = 5.0; // degrees per second at 1x, when tilt_speed is Custom
    static double tilt_preset(Speed speed);
    double        tilt_degrees_per_second() const;
    // The most the viewing angle changes however fast playback is.
    static constexpr double MaxTiltDegreesPerSecond = 20.0;
    // The tilt stops at these viewing angles, in degrees above the bed: straight down from above, and level with it,
    // so it never looks up from under the bed. It doesn't move an angle the user has set beyond them.
    static constexpr double MaxZenith = 90.0;
    static constexpr double MinZenith = 0.0;

    bool any() const { return orbit || follow_layer || tilt != Tilt::Off; }

    // Puts the camera back where it was when playback started, once it stops. Not a motion itself, so it
    // isn't in any(): with nothing moving the camera, there is nothing to put back.
    bool return_when_stopped = false;

    // What a playback step knows. Each motion reads only what it needs, so a new motion adds its inputs here
    // without changing how the others are called.
    struct Input
    {
        double dt             = 0.0; // seconds the step took
        double playback_speed = 1.0; // 1 for 1x
        double followed_z     = 0.0; // layer height the camera has followed to so far, in mm
        double layer_z        = 0.0; // top of the layer being shown, in mm
        double zenith         = 45.0; // the camera's viewing angle, in degrees above the bed
    };

    // What one playback step moves the camera by.
    struct Step
    {
        // Radians around the vertical axis, counter-clockwise seen from above.
        double azimuth = 0.0;
        // Millimetres to raise the camera, and what it looks at with it. The caller adds it to followed_z too.
        double target_dz = 0.0;
        // Radians to raise the viewing angle by; negative lowers it.
        double zenith = 0.0;
    };
    Step step(const Input& in) const;
};

} // namespace GUI
} // namespace Slic3r
