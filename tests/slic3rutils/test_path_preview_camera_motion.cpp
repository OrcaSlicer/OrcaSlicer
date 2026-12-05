#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "slic3r/GUI/PathPreviewCameraMotion.hpp"
#include "libslic3r/Geometry.hpp"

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
