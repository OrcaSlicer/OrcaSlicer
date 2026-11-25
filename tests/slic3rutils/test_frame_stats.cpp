#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <chrono>

#include "slic3r/GUI/FrameStats.hpp"

using Slic3r::GUI::FrameStats;
using Catch::Matchers::WithinAbs;
using namespace std::chrono_literals;

namespace {

// Frames of the given length one after another from start, the next one starting where the last one ended.
FrameStats::Clock::time_point build(FrameStats& stats, FrameStats::Clock::time_point start, int count, std::chrono::milliseconds length,
                                    FrameStats::Kind kind = FrameStats::Kind::Scene)
{
    for (int i = 0; i < count; ++i) {
        stats.add(start, start + length, kind);
        start += length;
    }
    return start;
}

} // namespace

TEST_CASE("Nothing is reported before the first frame", "[FrameStats]")
{
    const FrameStats             stats;
    const FrameStats::Summary s = stats.summary(FrameStats::Clock::time_point{} + 10s);
    CHECK_FALSE(s.mean_ms.has_value());
    CHECK_FALSE(s.p95_ms.has_value());
    CHECK(s.frames == 0);
}

TEST_CASE("A pause after turning the view keeps the time of the frames it built", "[FrameStats]")
{
    FrameStats stats;
    const auto end = build(stats, FrameStats::Clock::time_point{} + 100s, 30, 40ms);
    const FrameStats::Summary s = stats.summary(end + 5s);
    REQUIRE(s.mean_ms.has_value());
    CHECK_THAT(*s.mean_ms, WithinAbs(40.0, 1e-6));
    CHECK(s.frames == 0);
}

TEST_CASE("A stall shows in the 95th percentile", "[FrameStats]")
{
    FrameStats stats;
    auto       at = FrameStats::Clock::time_point{} + 100s;
    for (int i = 0; i < 5; ++i) {
        at = build(stats, at, 9, 16ms);
        at = build(stats, at, 1, 150ms);
    }
    const FrameStats::Summary s = stats.summary(at);
    REQUIRE(s.p95_ms.has_value());
    CHECK_THAT(*s.p95_ms, WithinAbs(150.0, 1e-6));
}

TEST_CASE("The frames of the last second are told apart by what they drew", "[FrameStats]")
{
    FrameStats stats;
    auto       at = FrameStats::Clock::time_point{} + 100s;
    at            = build(stats, at, 10, 40ms, FrameStats::Kind::Scene);
    at            = build(stats, at, 5, 2ms, FrameStats::Kind::Cached);
    at            = build(stats, at, 20, 28ms, FrameStats::Kind::Unchanged);
    const FrameStats::Summary s = stats.summary(at);
    CHECK(s.frames == 35);
    CHECK(s.scene == 10);
    CHECK(s.cached == 5);
    CHECK(s.unchanged == 20);
    REQUIRE(s.scene_mean_ms.has_value());
    CHECK_THAT(*s.scene_mean_ms, WithinAbs(40.0, 1e-6));
    REQUIRE(s.overlay_mean_ms.has_value());
    CHECK_THAT(*s.overlay_mean_ms, WithinAbs((5 * 2.0 + 20 * 28.0) / 25.0, 1e-6));
}

TEST_CASE("Only the frames that ended within the last second are counted per second", "[FrameStats]")
{
    FrameStats stats;
    const auto end = build(stats, FrameStats::Clock::time_point{} + 100s, 50, 30ms);
    CHECK(stats.summary(end).frames == 34);
}
