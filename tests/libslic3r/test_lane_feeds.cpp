#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

#include <cstddef>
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
