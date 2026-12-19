#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "slic3r/GUI/PathPreviewPlayback.hpp"
#include "slic3r/GUI/PathPreviewTimeline.hpp"

#include <vector>

using namespace Slic3r::GUI;
using Catch::Matchers::WithinAbs;

namespace {
constexpr double eps = 1e-9;

PathPreviewTimeline timeline_of(const std::vector<float>& durations)
{
    PathPreviewTimeline timeline;
    timeline.set_layer_times(durations);
    return timeline;
}
} // namespace

TEST_CASE("An empty timeline is at the start", "[PathPreviewTimeline]")
{
    const PathPreviewTimeline timeline;
    CHECK(timeline.empty());
    CHECK_THAT(timeline.total(), WithinAbs(0.0, eps));
    CHECK_THAT(timeline.time_at({3, 0.5}), WithinAbs(0.0, eps));
    const PathPreviewPosition pos = timeline.position_at(10.0);
    CHECK(pos.layer == 0);
    CHECK_THAT(pos.progress, WithinAbs(0.0, eps));
}

TEST_CASE("The total is the sum of the layer times", "[PathPreviewTimeline]")
{
    const auto timeline = timeline_of({10.f, 20.f, 30.f});
    CHECK(timeline.layers_count() == 3);
    CHECK_THAT(timeline.total(), WithinAbs(60.0, eps));
}

TEST_CASE("The time at a position spreads a layer's time over its moves", "[PathPreviewTimeline]")
{
    const auto timeline = timeline_of({10.f, 20.f, 30.f});
    CHECK_THAT(timeline.time_at({0, 0.0}), WithinAbs(0.0, eps));
    CHECK_THAT(timeline.time_at({1, 0.5}), WithinAbs(20.0, eps));
    CHECK_THAT(timeline.time_at({2, 1.0}), WithinAbs(60.0, eps));
    // Past the last layer is the end of the print.
    CHECK_THAT(timeline.time_at({7, 0.0}), WithinAbs(60.0, eps));
}

TEST_CASE("The position at a time is the inverse of the time at a position", "[PathPreviewTimeline]")
{
    const auto                timeline = timeline_of({10.f, 20.f, 30.f});
    const PathPreviewPosition start    = {GENERATE(0, 1, 2), GENERATE(0.0, 0.25, 0.9)};
    const PathPreviewPosition back     = timeline.position_at(timeline.time_at(start));
    CHECK(back.layer == start.layer);
    CHECK_THAT(back.progress, WithinAbs(start.progress, eps));
}

TEST_CASE("A time on a layer boundary starts the next layer", "[PathPreviewTimeline]")
{
    const auto                timeline = timeline_of({10.f, 20.f, 30.f});
    const PathPreviewPosition pos      = timeline.position_at(10.0);
    CHECK(pos.layer == 1);
    CHECK_THAT(pos.progress, WithinAbs(0.0, eps));
}

TEST_CASE("A time outside the print is clamped to it", "[PathPreviewTimeline]")
{
    const auto timeline = timeline_of({10.f, 20.f});

    const PathPreviewPosition before = timeline.position_at(-5.0);
    CHECK(before.layer == 0);
    CHECK_THAT(before.progress, WithinAbs(0.0, eps));

    const PathPreviewPosition after = timeline.position_at(1000.0);
    CHECK(after.layer == 1);
    CHECK_THAT(after.progress, WithinAbs(1.0, eps));
}

TEST_CASE("A layer that takes no time is never landed inside", "[PathPreviewTimeline]")
{
    // The second layer takes no time (negative counts as none), so the time where it would be is in the third.
    const auto timeline = timeline_of({10.f, -3.f, 10.f});
    CHECK_THAT(timeline.total(), WithinAbs(20.0, eps));
    const PathPreviewPosition pos = timeline.position_at(10.0);
    CHECK(pos.layer == 2);
    CHECK_THAT(pos.progress, WithinAbs(0.0, eps));
}
