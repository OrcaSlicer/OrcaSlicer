#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "slic3r/GUI/PathPreviewPlayback.hpp"

#include <algorithm>

using namespace Slic3r::GUI;
using Catch::Matchers::WithinAbs;

namespace {
constexpr double eps = 1e-9;
}

TEST_CASE("A paused playback does not move", "[PathPreviewPlayback]")
{
    PathPreviewPlayback       playback;
    const PathPreviewPosition start{3, 0.25};
    const PathPreviewPosition after = playback.advance(start, 10, 5.0);
    CHECK(after.layer == 3);
    CHECK_THAT(after.progress, WithinAbs(0.25, eps));
    CHECK_FALSE(playback.is_playing());
}

TEST_CASE("Moves mode draws one layer in the base time scaled by speed", "[PathPreviewPlayback]")
{
    const double        speed = GENERATE(0.5, 1.0, 4.0);
    PathPreviewPlayback playback;
    playback.set_speed(speed);
    PathPreviewPosition pos = playback.play({0, 0.0}, 0, 10);

    // Half the time a layer takes gets halfway through its moves.
    pos = playback.advance(pos, 10, 0.5 * PathPreviewPlayback::MovesSecondsPerLayer / speed);
    CHECK(pos.layer == 0);
    CHECK_THAT(pos.progress, WithinAbs(0.5, eps));
}

TEST_CASE("Moves mode carries the time left over into the next layer", "[PathPreviewPlayback]")
{
    PathPreviewPlayback playback;
    PathPreviewPosition pos = playback.play({2, 0.75}, 0, 10);

    // 0.25 of a layer finishes layer 2; the other 0.25 is spent on layer 3.
    pos = playback.advance(pos, 10, 0.5 * PathPreviewPlayback::MovesSecondsPerLayer);
    CHECK(pos.layer == 3);
    CHECK_THAT(pos.progress, WithinAbs(0.25, eps));
    CHECK(playback.is_playing());
}

TEST_CASE("A long step crosses as many layers as it covers", "[PathPreviewPlayback]")
{
    PathPreviewPlayback playback;
    playback.set_mode(PathPreviewPlayback::Mode::Layers);
    PathPreviewPosition pos = playback.play({0, 0.0}, 0, 20);

    pos = playback.advance(pos, 20, 3.5 * PathPreviewPlayback::LayersSecondsPerLayer);
    CHECK(pos.layer == 3);
    // Layers mode shows every layer whole.
    CHECK_THAT(pos.progress, WithinAbs(1.0, eps));

    // The half layer left over from the first step counts towards the next one.
    pos = playback.advance(pos, 20, 0.5 * PathPreviewPlayback::LayersSecondsPerLayer);
    CHECK(pos.layer == 4);
}

TEST_CASE("Playback pauses at the end of the last layer", "[PathPreviewPlayback]")
{
    const auto          mode = GENERATE(PathPreviewPlayback::Mode::Moves, PathPreviewPlayback::Mode::Layers);
    PathPreviewPlayback playback;
    playback.set_mode(mode);
    PathPreviewPosition pos = playback.play({8, 0.0}, 0, 10);

    pos = playback.advance(pos, 10, 100.0);
    CHECK(pos.layer == 10);
    CHECK_THAT(pos.progress, WithinAbs(1.0, eps));
    CHECK_FALSE(playback.is_playing());
}

TEST_CASE("Playing from the end starts over at the first layer", "[PathPreviewPlayback]")
{
    PathPreviewPlayback       playback;
    const PathPreviewPosition pos = playback.play({10, 1.0}, 4, 10);
    CHECK(pos.layer == 4);
    CHECK_THAT(pos.progress, WithinAbs(0.0, eps));
    CHECK(playback.is_playing());
}

TEST_CASE("Playing from the middle keeps the position", "[PathPreviewPlayback]")
{
    PathPreviewPlayback       playback;
    const PathPreviewPosition pos = playback.play({6, 0.4}, 0, 10);
    CHECK(pos.layer == 6);
    CHECK_THAT(pos.progress, WithinAbs(0.4, eps));
}

TEST_CASE("A speed of zero or less is ignored", "[PathPreviewPlayback]")
{
    PathPreviewPlayback playback;
    playback.set_speed(2.0);
    playback.set_speed(GENERATE(0.0, -1.0));
    CHECK_THAT(playback.speed(), WithinAbs(2.0, eps));
}

TEST_CASE("The offered speeds are ascending and include 1x", "[PathPreviewPlayback]")
{
    const auto& speeds = PathPreviewPlayback::speeds();
    REQUIRE_FALSE(speeds.empty());
    CHECK(std::is_sorted(speeds.begin(), speeds.end()));
    CHECK(std::find(speeds.begin(), speeds.end(), 1.0) != speeds.end());
}
