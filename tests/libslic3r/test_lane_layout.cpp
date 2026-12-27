#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/LaneLayout.hpp"
#include "libslic3r/libslic3r.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <math.h>
#include <optional>
#include <vector>

using namespace Slic3r;

namespace {

constexpr size_t filament_count = 5;
constexpr size_t toolhead_count = 4;
// Toolhead 1 is fed by lanes 1 and 2; toolheads 2 to 4 by one lane each.
const std::vector<int> two_lanes_on_toolhead_1{ 1, 1, 2, 3, 4 };

// Flush volume (mm3) between two 0-based filaments in the block of a 0-based toolhead.
// Every (toolhead, from, to) gives a different value, so a wrong pair or block shows up.
double flush_volume(size_t toolhead, size_t from, size_t to)
{
    return from == to ? 0. : 100. + 40. * double(from) + 3. * double(to) + 7. * double(toolhead);
}

double filament_cross_section() { return M_PI / 4. * 1.75 * 1.75; }

LaneFlushSettings flush_settings(size_t filaments = filament_count, size_t toolheads = toolhead_count)
{
    LaneFlushSettings settings;
    settings.filament_count = filaments;
    settings.toolhead_count = toolheads;
    for (size_t toolhead = 0; toolhead < toolheads; ++toolhead)
        for (size_t from = 0; from < filaments; ++from)
            for (size_t to = 0; to < filaments; ++to)
                settings.flush_volumes_matrix.push_back(flush_volume(toolhead, from, to));
    settings.flush_multiplier.assign(toolheads, 1.);
    settings.grab_length.assign(toolheads, 0.);
    settings.filament_diameter.assign(filaments, 1.75);
    return settings;
}

// A print whose filament order does not depend on the toolheads.
FilamentSequenceOnToolheads always(const std::vector<unsigned int> &sequence)
{
    return [sequence](const std::vector<int> &) { return sequence; };
}

} // namespace

TEST_CASE("lane_layout_cost adds up the flushes of the toolheads that change filament", "[LaneLayout]")
{
    // 0-based filaments. Toolhead 1 prints 0, 1, 0; toolheads 2 and 3 keep their filament.
    const std::vector<unsigned int> sequence{ 0, 2, 1, 2, 3, 0, 3 };
    const LaneLayoutCost            cost = lane_layout_cost(sequence, two_lanes_on_toolhead_1, flush_settings());

    // Filament 0 is the first of toolhead 1, so only the swaps to 1 and back flush.
    const double volume = flush_volume(0, 0, 1) + flush_volume(0, 1, 0);
    CHECK(cost.lane_swaps == 2);
    CHECK_THAT(cost.flushed_length, Catch::Matchers::WithinAbs(volume / filament_cross_section(), 1e-6));
}

TEST_CASE("lane_layout_cost applies the multiplier and the grab length of the toolhead", "[LaneLayout]")
{
    LaneFlushSettings settings = flush_settings();
    settings.flush_multiplier[0] = 2.;
    settings.grab_length[0]      = 10.;
    const LaneLayoutCost cost = lane_layout_cost({ 2, 0, 1 }, two_lanes_on_toolhead_1, settings);

    const double lane_swap = flush_volume(0, 0, 1) * 2. - 10. * 2.4;
    CHECK(cost.lane_swaps == 1);
    CHECK_THAT(cost.flushed_length, Catch::Matchers::WithinAbs(lane_swap / filament_cross_section(), 1e-6));
}

TEST_CASE("best_lane_layout puts filaments that alternate on different toolheads", "[LaneLayout]")
{
    // Filaments 0 and 1 alternate on the shared toolhead; filament 4 is printed once.
    const std::vector<unsigned int>       sequence{ 0, 1, 0, 1, 0, 1, 2, 4 };
    const std::optional<LaneLayoutAdvice> advice = best_lane_layout(always(sequence), two_lanes_on_toolhead_1, flush_settings());

    REQUIRE(advice);
    // Toolhead 1: 0 -> 1 103 and 1 -> 0 140 in turn: 3 * 103 + 2 * 140 = 589.
    CHECK(advice->current.lane_swaps == 5);
    CHECK_THAT(advice->current.flushed_length, Catch::Matchers::WithinAbs(589. / filament_cross_section(), 1e-6));
    // Filament 0 or 1 exchanges lanes with the unprinted filament 3, on toolhead 3: no toolhead swaps
    // lanes, and with no free lane no layout that flushes nothing moves fewer filaments.
    const std::vector<int> &lane = advice->lane_of_filament;
    REQUIRE(lane.size() == filament_count);
    CHECK(two_lanes_on_toolhead_1[lane[0]] != two_lanes_on_toolhead_1[lane[1]]);
    int moved = 0;
    for (size_t filament = 0; filament < lane.size(); ++filament)
        moved += lane[filament] != int(filament);
    CHECK(moved == 2);
    CHECK(advice->best.lane_swaps == 0);
    CHECK_THAT(advice->best.flushed_length, Catch::Matchers::WithinAbs(0., 1e-6));
}

TEST_CASE("best_lane_layout moves a filament to a free lane when the project has fewer filaments than lanes", "[LaneLayout]")
{
    // Three filaments on five lanes: filaments 0 and 1 alternate on the shared toolhead.
    constexpr size_t                      project_filaments = 3;
    const std::vector<unsigned int>       sequence{ 0, 1, 0, 1, 0, 1, 2 };
    const std::optional<LaneLayoutAdvice> advice = best_lane_layout(always(sequence), two_lanes_on_toolhead_1, flush_settings(project_filaments));

    REQUIRE(advice);
    const std::vector<int> &lane = advice->lane_of_filament;
    REQUIRE(lane.size() == project_filaments);
    CHECK(two_lanes_on_toolhead_1[lane[0]] != two_lanes_on_toolhead_1[lane[1]]);
    int moved = 0;
    for (size_t filament = 0; filament < lane.size(); ++filament)
        if (lane[filament] != int(filament)) {
            ++moved;
            // A lane no filament of the project is in, so nothing is displaced.
            CHECK(lane[filament] >= int(project_filaments));
        }
    CHECK(moved == 1);
    CHECK(advice->best.lane_swaps == 0);
}

TEST_CASE("best_lane_layout keeps a layout that nothing beats", "[LaneLayout]")
{
    // Filaments 0 and 1, the ones of the shared toolhead, are not printed.
    const std::optional<LaneLayoutAdvice> advice = best_lane_layout(always({ 2, 3, 4, 2, 3, 4 }), two_lanes_on_toolhead_1, flush_settings());

    REQUIRE(advice);
    CHECK_FALSE(advice->moves_filaments());
    CHECK(advice->best.lane_swaps == advice->current.lane_swaps);
    CHECK_THAT(advice->best.flushed_length, Catch::Matchers::WithinAbs(advice->current.flushed_length, 1e-6));
}

TEST_CASE("best_lane_layout never gives a toolhead more filaments than it has lanes", "[LaneLayout]")
{
    // Toolhead 1 is fed by lane 1, toolhead 2 by lanes 2 and 3.
    const std::vector<int> lane_toolheads{ 1, 2, 2 };
    // On toolhead 2 the forward changes 0 -> 1, 1 -> 2 and 2 -> 0 flush nothing, so with all three
    // filaments there nothing would flush.
    LaneFlushSettings settings = flush_settings(3);
    for (const size_t idx : { 1, 5, 6 }) // (0, 1), (1, 2), (2, 0) in toolhead 2's 3 x 3 block
        settings.flush_volumes_matrix[3 * 3 + idx] = 0.;
    const std::optional<LaneLayoutAdvice> advice = best_lane_layout(always({ 0, 1, 2, 0, 1, 2 }), lane_toolheads, settings);

    REQUIRE(advice);
    // Toolhead 2 holds two filaments, 3 lane swaps. 1 and 2: 1 -> 2 0, 2 -> 1 190, 1 -> 2 0 = 190
    // (current); 0 and 1: 0 -> 1 0, 1 -> 0 147, 0 -> 1 0 = 147; 0 and 2: 0 -> 2 113, 2 -> 0 0, 0 -> 2 113 = 226.
    CHECK(advice->current.lane_swaps == 3);
    CHECK_THAT(advice->current.flushed_length, Catch::Matchers::WithinAbs(190. / filament_cross_section(), 1e-6));
    CHECK(advice->lane_of_filament == std::vector<int>{ 2, 1, 0 });
    CHECK(advice->best.lane_swaps == 3);
    CHECK_THAT(advice->best.flushed_length, Catch::Matchers::WithinAbs(147. / filament_cross_section(), 1e-6));
}

TEST_CASE("best_lane_layout keeps every filament in its lane when no toolhead swaps lanes", "[LaneLayout]")
{
    // Filaments 0 and 1 share toolhead 1 and only 0 prints. A change from 1 to 0 flushes the most, so
    // the first load of toolhead 1 would flush less with another filament beside 1.
    LaneFlushSettings settings = flush_settings();
    settings.flush_volumes_matrix[1 * filament_count + 0] = 500.;
    const std::optional<LaneLayoutAdvice> advice = best_lane_layout(always({ 0, 2, 3, 4, 0, 2, 3, 4 }), two_lanes_on_toolhead_1, settings);

    REQUIRE(advice);
    CHECK_FALSE(advice->moves_filaments());
    CHECK(advice->current.lane_swaps == 0);
    CHECK_THAT(advice->current.flushed_length, Catch::Matchers::WithinAbs(0., 1e-6));
    CHECK(advice->best.lane_swaps == 0);
    CHECK_THAT(advice->best.flushed_length, Catch::Matchers::WithinAbs(0., 1e-6));
}

TEST_CASE("best_lane_layout gives nothing for a printed filament without a lane", "[LaneLayout]")
{
    CHECK_FALSE(best_lane_layout(always({ 0, 5 }), two_lanes_on_toolhead_1, flush_settings()));
    CHECK_FALSE(best_lane_layout(always({ 0, 1 }), {}, flush_settings()));
}

TEST_CASE("best_lane_layout costs each layout with the order the filaments print in on it", "[LaneLayout]")
{
    // While filaments 0 and 1 share toolhead 1 they alternate three times before 2, 3 and 4 print
    // once; apart, all five print in turn three times, so the partner on toolhead 1 alternates too.
    const std::vector<unsigned int>   shared{ 0, 1, 0, 1, 0, 1, 2, 3, 4 };
    const std::vector<unsigned int>   apart{ 0, 1, 2, 3, 4, 0, 1, 2, 3, 4, 0, 1, 2, 3, 4 };
    const FilamentSequenceOnToolheads sequence_on = [&shared, &apart](const std::vector<int> &toolhead_of_filament) {
        return toolhead_of_filament[0] == toolhead_of_filament[1] ? shared : apart;
    };
    const std::optional<LaneLayoutAdvice> advice = best_lane_layout(sequence_on, two_lanes_on_toolhead_1, flush_settings());

    REQUIRE(advice);
    // Shared: 0 -> 1 103 * 3 + 1 -> 0 140 * 2 = 589. Apart, the cheapest pair on toolhead 1 is 0 and 2:
    // 0 -> 2 106 * 3 + 2 -> 0 180 * 2 = 678; in the shared order it would flush 0 -> 2 106 once.
    CHECK_FALSE(advice->moves_filaments());
    CHECK(advice->best.lane_swaps == 5);
    CHECK_THAT(advice->best.flushed_length, Catch::Matchers::WithinAbs(589. / filament_cross_section(), 1e-6));
}

TEST_CASE("best_lane_layout improves the layout of a printer with too many layouts to try them all", "[LaneLayout]")
{
    // 8 toolheads fed by 20 lanes in mixed order: toolheads 4, 6, 7 and 8 by two, the others by three.
    const std::vector<int> lane_toolheads{ 3, 1, 3, 2, 8, 5, 1, 6, 4, 7, 2, 5, 8, 6, 4, 7, 1, 3, 2, 5 };
    const size_t           filaments = lane_toolheads.size();
    // Filaments 0 to 4 print in turn 30 times, too many layouts to try (max_layouts_tried, 2000, in
    // LaneLayout.cpp). Filaments 0 and 2 share toolhead 3; 1, 3 and 4 have a toolhead each.
    std::vector<unsigned int> sequence;
    for (int round = 0; round < 30; ++round)
        for (unsigned int filament = 0; filament < 5; ++filament)
            sequence.push_back(filament);
    // The search may call the provider from several threads at once.
    std::atomic<int>                  calls{ 0 };
    const FilamentSequenceOnToolheads sequence_on = [&calls, &sequence](const std::vector<int> &) {
        ++calls;
        return sequence;
    };
    const LaneFlushSettings               settings = flush_settings(filaments, 8);
    const std::optional<LaneLayoutAdvice> advice   = best_lane_layout(sequence_on, lane_toolheads, settings);

    REQUIRE(advice);
    // Two printed filaments on a toolhead change 30 + 29 times; with a toolhead each nothing flushes.
    CHECK(advice->current.lane_swaps == 59);
    CHECK(advice->best.lane_swaps == 0);
    CHECK(advice->best.flushed_length < advice->current.flushed_length);
    // One filament a lane, so no toolhead gets more filaments than it has lanes.
    const std::vector<int> &lane = advice->lane_of_filament;
    REQUIRE(lane.size() == filaments);
    std::vector<int> filaments_in_lane(filaments, 0);
    std::vector<int> toolhead_of_filament(filaments);
    for (size_t filament = 0; filament < filaments; ++filament) {
        REQUIRE(lane[filament] >= 0);
        REQUIRE(size_t(lane[filament]) < filaments);
        ++filaments_in_lane[size_t(lane[filament])];
        toolhead_of_filament[filament] = lane_toolheads[size_t(lane[filament])];
    }
    CHECK(filaments_in_lane == std::vector<int>(filaments, 1));
    // The advised layout costs what was promised.
    const LaneLayoutCost advised = lane_layout_cost(sequence, toolhead_of_filament, settings);
    CHECK(advised.lane_swaps == advice->best.lane_swaps);
    CHECK_THAT(advised.flushed_length, Catch::Matchers::WithinAbs(advice->best.flushed_length, 1e-6));
    // The current layout, then one call a layout tried, and the advised layout.
    CHECK(calls.load() <= 2000 + 2);
}
