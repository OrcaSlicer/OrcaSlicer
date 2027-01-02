#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

#include <cstddef>
#include <map>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;

namespace {

std::vector<std::pair<int, int>> toolheads_and_positions(const std::vector<LaneFeed> &lanes)
{
    std::vector<std::pair<int, int>> pairs;
    for (const LaneFeed &lane : lanes)
        pairs.emplace_back(lane.toolhead, lane.position);
    return pairs;
}

// A full config for a printer with `toolheads` nozzles and the given map text.
DynamicPrintConfig printer_config(size_t toolheads, const std::string &lane_feeds, bool single_extruder_multi_material = false)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats(toolheads, 0.4));
    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(single_extruder_multi_material));
    config.set_key_value("lane_feeds", new ConfigOptionString(lane_feeds));
    return config;
}

int filament_map_mode(const DynamicPrintConfig &config)
{
    return config.option("filament_map_mode")->getInt();
}

} // namespace

TEST_CASE("parse_lane_feeds reads one 1-based toolhead per lane", "[LaneFeeds]")
{
    CHECK(parse_lane_feeds("1,1,2,3,4", 4) == std::vector<int>({ 1, 1, 2, 3, 4 }));
    CHECK(parse_lane_feeds(" 1 , 1,2 ,3, 4 ", 4) == std::vector<int>({ 1, 1, 2, 3, 4 }));
    CHECK(parse_lane_feeds("2", 2) == std::vector<int>({ 2 }));
}

TEST_CASE("parse_lane_feeds rejects text that is not a list of the printer's toolheads", "[LaneFeeds]")
{
    const std::string text = GENERATE(as<std::string>(),
        "",          // blank
        "   ",       // blank
        "1,x,2",     // not a number
        "1,1.5",     // not an integer
        "1,,2",      // empty entry
        "1,2,5",     // past the toolhead count
        "0,1",       // toolheads are numbered from 1
        "-1,1");
    CAPTURE(text);
    CHECK(parse_lane_feeds(text, 4).empty());
}

TEST_CASE("parse_lane_feeds rejects a list that names a position", "[LaneFeeds]")
{
    const std::string text = GENERATE(as<std::string>(), "1:1", "1,2:1", "1:1,2");
    CAPTURE(text);
    CHECK(parse_lane_feeds(text, 2).empty());
}

TEST_CASE("parse_lane_feed_list reads a toolhead and a position on it for each lane", "[LaneFeeds]")
{
    using Lanes = std::vector<std::pair<int, int>>;
    const auto [text, expected] = GENERATE(table<std::string, Lanes>({
        {"1:1,1:9", Lanes{{1, 1}, {1, 9}}},
        {"1:3", Lanes{{1, 3}}},
        {"1,2:6", Lanes{{1, 0}, {2, 6}}},
        {" 1 : 2 , 2:1 ", Lanes{{1, 2}, {2, 1}}},
        {"2,1", Lanes{{2, 0}, {1, 0}}},
    }));
    CAPTURE(text);
    CHECK(toolheads_and_positions(parse_lane_feed_list(text, {9, 6})) == expected);
}

TEST_CASE("parse_lane_feed_list rejects what is not a toolhead or a position on it", "[LaneFeeds]")
{
    const std::string text = GENERATE(as<std::string>(),
        "", "1:", ":1", "1:0", "1:10", "2:1", "2:2", "3:1", "0:1", "1:x", "1:-1", "1:1.5", "1:1:1", "1::1", "1:1234567890", "1:1,",
        "1:1,,1:2", "1,1:10", "1:1,x");
    CAPTURE(text);
    CHECK(parse_lane_feed_list(text, {9, 1}).empty());
}

TEST_CASE("lane_feed_list_text writes back the list that parse_lane_feed_list read", "[LaneFeeds]")
{
    const auto [text, positions] = GENERATE(table<std::string, std::vector<int>>({
        {"2,1,1,3,2", {1, 1, 1}},
        {"1:1,1:1,1:2", {9}},
        {"1,2:1,2:2,2:3", {1, 6}},
        {"1,1,1,1", {9}},
        {"", {1, 1}},
    }));
    CAPTURE(text);
    CHECK(lane_feed_list_text(parse_lane_feed_list(text, positions)) == text);
}

TEST_CASE("A list of more than MAXIMUM_EXTRUDER_NUMBER entries is void", "[LaneFeeds]")
{
    const auto entries = [](size_t count) {
        std::string text = "1";
        for (size_t i = 1; i < count; ++i)
            text += ",1";
        return text;
    };
    CHECK(parse_lane_feeds(entries(MAXIMUM_EXTRUDER_NUMBER), 1).size() == MAXIMUM_EXTRUDER_NUMBER);
    CHECK(parse_lane_feeds(entries(MAXIMUM_EXTRUDER_NUMBER + 1), 1).empty());
    CHECK(parse_lane_feed_list(entries(MAXIMUM_EXTRUDER_NUMBER), {1}).size() == MAXIMUM_EXTRUDER_NUMBER);
    CHECK(parse_lane_feed_list(entries(MAXIMUM_EXTRUDER_NUMBER + 1), {1}).empty());
}

TEST_CASE("parse_lane_feed_list takes its toolhead count from the positions", "[LaneFeeds]")
{
    CHECK(parse_lane_feed_list("1,2", {1}).empty());
    CHECK(parse_lane_feed_list("1,2", {1, 1}).size() == 2);
}

TEST_CASE("apply_lane_feeds writes the filament map and selects the manual mode", "[LaneFeeds]")
{
    SECTION("slots past the end of the list keep their toolhead") {
        DynamicPrintConfig config = printer_config(4, "1,1,2,3,4");
        config.set_key_value("filament_diameter", new ConfigOptionFloats(6, 1.75));
        config.set_key_value("filament_map", new ConfigOptionInts{ 4, 4, 4, 4, 1, 3 });
        config.set_key_value("filament_map_mode", new ConfigOptionEnum<FilamentMapMode>(fmmAutoForFlush));

        REQUIRE(apply_lane_feeds(config));
        CHECK(config.option<ConfigOptionInts>("filament_map")->values == std::vector<int>({ 1, 1, 2, 3, 4, 3 }));
        CHECK(filament_map_mode(config) == int(fmmManual));
    }

    SECTION("a printer the map does not apply to is left alone") {
        const bool single_extruder_multi_material = GENERATE(false, true);
        // Blank text on a multi-toolhead printer, or valid text on a single-nozzle setup.
        DynamicPrintConfig config = single_extruder_multi_material ? printer_config(4, "1,1,2,3,4", true) : printer_config(4, "");
        config.set_key_value("filament_map", new ConfigOptionInts{ 4, 3, 2, 1, 1 });
        config.set_key_value("filament_map_mode", new ConfigOptionEnum<FilamentMapMode>(fmmAutoForFlush));

        REQUIRE_FALSE(apply_lane_feeds(config));
        CHECK(config.option<ConfigOptionInts>("filament_map")->values == std::vector<int>({ 4, 3, 2, 1, 1 }));
        CHECK(filament_map_mode(config) == int(fmmAutoForFlush));
    }

    SECTION("a filament map apart from the config, as the GUI's full config builds, gets the same wiring") {
        DynamicPrintConfig config = printer_config(4, "1,1,2,3,4");
        std::vector<int> filament_map{ 4, 4, 4, 4, 1, 3 };

        REQUIRE(apply_lane_feeds(config, filament_map));
        CHECK(filament_map == std::vector<int>({ 1, 1, 2, 3, 4, 3 }));
        // Fewer filaments than lanes take the first lanes.
        std::vector<int> short_map{ 4, 4 };
        REQUIRE(apply_lane_feeds(config, short_map));
        CHECK(short_map == std::vector<int>({ 1, 1 }));

        std::vector<int> unwired_map{ 4, 3 };
        config = printer_config(4, "");
        REQUIRE_FALSE(apply_lane_feeds(config, unwired_map));
        CHECK(unwired_map == std::vector<int>({ 4, 3 }));
    }
}

TEST_CASE("A synced filament leaves its lane only where the printer is told which lane to load", "[LaneFeeds]")
{
    DynamicPrintConfig config = printer_config(4, "1,1,2,3,4");
    // Filament 1 is in a lane of toolhead 4, and filament 7 past the last lane.
    const std::vector<int> synced{4, 0, 0, 0, 0, 0, 2};
    CHECK(planned_lane_toolheads(config, synced) == std::vector<int>{1, 1, 2, 3, 4});
    config.set_key_value("device_changer", new ConfigOptionString("afc"));
    CHECK(planned_lane_toolheads(config, {}) == std::vector<int>{1, 1, 2, 3, 4});
    CHECK(planned_lane_toolheads(config, synced) == std::vector<int>{4, 1, 2, 3, 4, 0, 2});
    CHECK(planned_lane_toolheads(config, {5}) == std::vector<int>{1, 1, 2, 3, 4});

    std::vector<int> filament_map(7, 3);
    REQUIRE(apply_lane_feeds(config, synced, filament_map));
    CHECK(filament_map == std::vector<int>{4, 1, 2, 3, 4, 3, 2});
}

TEST_CASE("filaments_sharing_a_toolhead lists the filaments of each toolhead that has several", "[LaneFeeds]")
{
    using FilamentsOfToolhead = std::map<int, std::vector<size_t>>;

    SECTION("one shared toolhead") {
        CHECK(filaments_sharing_a_toolhead({ 1, 1, 2, 3, 4 }, { 0, 1, 2, 3, 4 }) == FilamentsOfToolhead{ { 1, { 0, 1 } } });
    }

    SECTION("several shared toolheads keep the order of the filaments") {
        CHECK(filaments_sharing_a_toolhead({ 2, 1, 2, 1, 3 }, { 0, 1, 2, 3, 4 }) == FilamentsOfToolhead{ { 1, { 1, 3 } }, { 2, { 0, 2 } } });
    }

    SECTION("only the given filaments count") {
        CHECK(filaments_sharing_a_toolhead({ 1, 1, 2, 2 }, { 0, 2, 3 }) == FilamentsOfToolhead{ { 2, { 2, 3 } } });
    }

    SECTION("nothing without a shared toolhead, a list, or a toolhead for the filament") {
        CHECK(filaments_sharing_a_toolhead({ 1, 2, 3, 4 }, { 0, 1, 2, 3 }).empty());
        CHECK(filaments_sharing_a_toolhead({}, { 0, 1 }).empty());
        CHECK(filaments_sharing_a_toolhead({ 1 }, { 0, 1, 2 }).empty());
    }
}
