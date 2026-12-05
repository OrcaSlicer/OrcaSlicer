#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "slic3r/GUI/PathPreviewCameraMotion.hpp"
#include "libslic3r/Geometry.hpp"

#include <cmath>

using namespace Slic3r::GUI;
using Catch::Matchers::WithinAbs;
using Slic3r::Geometry::deg2rad;
using OrbitSpeed = PathPreviewCameraMotion::OrbitSpeed;

namespace {
constexpr double eps = 1e-9;
}

TEST_CASE("The camera stays still by default", "[PathPreviewCameraMotion]")
{
    const PathPreviewCameraMotion motion;
    CHECK_FALSE(motion.any());
    CHECK_THAT(motion.step({1.0, 1.0}).azimuth, WithinAbs(0.0, eps));
}

TEST_CASE("Orbit turns the camera at its speed", "[PathPreviewCameraMotion]")
{
    const OrbitSpeed        speed = GENERATE(OrbitSpeed::Slow, OrbitSpeed::Normal, OrbitSpeed::Fast);
    PathPreviewCameraMotion motion;
    motion.orbit       = true;
    motion.orbit_speed = speed;
    CHECK(motion.any());
    CHECK_THAT(motion.step({0.5, 1.0}).azimuth, WithinAbs(deg2rad(0.5 * PathPreviewCameraMotion::orbit_degrees_per_second(speed)), eps));
}

TEST_CASE("The orbit speeds are ascending", "[PathPreviewCameraMotion]")
{
    CHECK(PathPreviewCameraMotion::orbit_degrees_per_second(OrbitSpeed::Slow) <
          PathPreviewCameraMotion::orbit_degrees_per_second(OrbitSpeed::Normal));
    CHECK(PathPreviewCameraMotion::orbit_degrees_per_second(OrbitSpeed::Normal) <
          PathPreviewCameraMotion::orbit_degrees_per_second(OrbitSpeed::Fast));
}

TEST_CASE("Faster playback orbits faster, up to a limit", "[PathPreviewCameraMotion]")
{
    PathPreviewCameraMotion motion;
    motion.orbit       = true;
    motion.orbit_speed = OrbitSpeed::Normal;
    const double base  = PathPreviewCameraMotion::orbit_degrees_per_second(OrbitSpeed::Normal);

    CHECK_THAT(motion.step({1.0, 2.0}).azimuth, WithinAbs(deg2rad(2.0 * base), eps));
    CHECK_THAT(motion.step({1.0, 16.0}).azimuth, WithinAbs(deg2rad(PathPreviewCameraMotion::MaxOrbitDegreesPerSecond), eps));
}

TEST_CASE("A step that takes no time or plays at no speed does not move the camera", "[PathPreviewCameraMotion]")
{
    PathPreviewCameraMotion motion;
    motion.orbit = true;
    CHECK_THAT(motion.step({0.0, 1.0}).azimuth, WithinAbs(0.0, eps));
    CHECK_THAT(motion.step({-1.0, 1.0}).azimuth, WithinAbs(0.0, eps));
    CHECK_THAT(motion.step({1.0, 0.0}).azimuth, WithinAbs(0.0, eps));
}

TEST_CASE("Following the layer moves the camera by the layer's climb", "[PathPreviewCameraMotion]")
{
    PathPreviewCameraMotion motion;
    motion.follow_layer = true;
    CHECK(motion.any());

    PathPreviewCameraMotion::Input in;
    in.dt       = 0.1;
    in.followed_z = 10.0;
    in.layer_z  = GENERATE(2.0, 30.0);
    const double dz = motion.step(in).target_dz;
    // Towards the layer, and never past it.
    CHECK(dz * (in.layer_z - in.followed_z) > 0.0);
    CHECK(std::abs(dz) < std::abs(in.layer_z - in.followed_z));
}

TEST_CASE("Following the layer closes the gap at the same rate however the steps fall", "[PathPreviewCameraMotion]")
{
    PathPreviewCameraMotion motion;
    motion.follow_layer = true;

    // One step of 0.3 s and three of 0.1 s end up at the same height.
    PathPreviewCameraMotion::Input in;
    in.layer_z         = 20.0;
    in.dt              = 0.3;
    const double whole = in.followed_z + motion.step(in).target_dz;

    double z = 0.0;
    in.dt    = 0.1;
    for (int i = 0; i < 3; ++i) {
        in.followed_z = z;
        z += motion.step(in).target_dz;
    }
    CHECK_THAT(z, WithinAbs(whole, 1e-9));
    // After FollowSeconds about two thirds of the gap is closed.
    CHECK_THAT(whole, WithinAbs(20.0 * (1.0 - std::exp(-1.0)), 1e-9));
}

TEST_CASE("Without following the layer the camera's height stays put", "[PathPreviewCameraMotion]")
{
    PathPreviewCameraMotion        motion;
    PathPreviewCameraMotion::Input in;
    in.dt      = 1.0;
    in.layer_z = 50.0;
    CHECK_THAT(motion.step(in).target_dz, WithinAbs(0.0, eps));
}

TEST_CASE("Tilting raises or lowers the viewing angle at its speed", "[PathPreviewCameraMotion]")
{
    PathPreviewCameraMotion motion;
    CHECK_THAT(motion.step({1.0, 1.0}).zenith, WithinAbs(0.0, eps));

    motion.tilt = PathPreviewCameraMotion::Tilt::Up;
    CHECK(motion.any());
    const double degrees = PathPreviewCameraMotion::TiltDegreesPerSecond;
    CHECK_THAT(motion.step({1.0, 1.0}).zenith, WithinAbs(deg2rad(degrees), eps));
    motion.tilt = PathPreviewCameraMotion::Tilt::Down;
    CHECK_THAT(motion.step({1.0, 1.0}).zenith, WithinAbs(-deg2rad(degrees), eps));
}

TEST_CASE("Faster playback tilts faster, up to a limit", "[PathPreviewCameraMotion]")
{
    PathPreviewCameraMotion motion;
    motion.tilt = PathPreviewCameraMotion::Tilt::Up;
    PathPreviewCameraMotion::Input in;
    in.dt     = 0.5;
    in.zenith = 10.0;

    in.playback_speed = 2.0;
    CHECK_THAT(motion.step(in).zenith, WithinAbs(deg2rad(0.5 * 2.0 * PathPreviewCameraMotion::TiltDegreesPerSecond), eps));
    in.playback_speed = 16.0;
    CHECK_THAT(motion.step(in).zenith, WithinAbs(deg2rad(0.5 * PathPreviewCameraMotion::MaxTiltDegreesPerSecond), eps));
}

TEST_CASE("Tilting stops at the top view and at the bed", "[PathPreviewCameraMotion]")
{
    PathPreviewCameraMotion        motion;
    PathPreviewCameraMotion::Input in;
    in.dt = 1.0;

    // Close to a limit it goes only as far as the limit.
    motion.tilt = PathPreviewCameraMotion::Tilt::Up;
    in.zenith   = PathPreviewCameraMotion::MaxZenith - 1.0;
    CHECK_THAT(motion.step(in).zenith, WithinAbs(deg2rad(1.0), eps));
    motion.tilt = PathPreviewCameraMotion::Tilt::Down;
    in.zenith   = PathPreviewCameraMotion::MinZenith + 1.0;
    CHECK_THAT(motion.step(in).zenith, WithinAbs(-deg2rad(1.0), eps));

    // Past a limit, where the user put it, it stays put rather than jumping back.
    in.zenith = PathPreviewCameraMotion::MinZenith - 20.0;
    CHECK_THAT(motion.step(in).zenith, WithinAbs(0.0, eps));
}
