#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include "slic3r/Utils/MoonrakerToolMap.hpp"

using namespace Slic3r;

namespace {
// Four lanes, each loaded by the tool of its own number
std::vector<AfcLane> identity_lanes()
{
    return {{"lane1", {"T0"}}, {"lane2", {"T1"}}, {"lane3", {"T2"}}, {"lane4", {"T3"}}};
}
const std::vector<std::string> four_tools{"T0", "T1", "T2", "T3"};
} // namespace

TEST_CASE("A tray mapping keeps one entry per filament, with -1 where no tray was picked", "[MoonrakerToolMap]")
{
    CHECK(parse_tray_mapping("[2, -1, 0]") == std::vector<int>{2, -1, 0});
    // The dialog sends external spool picks as -1, and other values are not trays
    CHECK(parse_tray_mapping("[1, \"x\", null]") == std::vector<int>{1, -1, -1});
}

TEST_CASE("A tray mapping that picks no tray is empty, so the printer's own mapping stays", "[MoonrakerToolMap]")
{
    CHECK(parse_tray_mapping("").empty());
    CHECK(parse_tray_mapping("not json").empty());
    CHECK(parse_tray_mapping("[]").empty());
    CHECK(parse_tray_mapping("[-1, -1]").empty());
}

TEST_CASE("AFC moves each filament's tool to the lane picked for it", "[MoonrakerToolMap]")
{
    std::string script, error;
    // Filament 1 from the lane T2 loads, filament 2 from the lane T0 loads
    REQUIRE(build_afc_map_script({2, 0}, identity_lanes(), four_tools, false, script, error));
    CHECK(script == "SET_MAP LANE=lane3 MAP=T0\nSET_MAP LANE=lane1 MAP=T1");
}

TEST_CASE("AFC gets no command for a filament whose tool already loads the picked lane", "[MoonrakerToolMap]")
{
    std::string script = "stale", error;
    REQUIRE(build_afc_map_script({0, 1, -1, 3}, identity_lanes(), four_tools, false, script, error));
    CHECK(script.empty());
}

TEST_CASE("AFC lanes are found by the tool they load, whatever their names", "[MoonrakerToolMap]")
{
    // A CANVAS where the user has already swapped T0 and T1
    const std::vector<AfcLane> lanes{{"CANVAS_1", {"T1"}}, {"CANVAS_2", {"T0"}}, {"CANVAS_3", {"T2"}}, {"CANVAS_4", {"T3"}}};
    std::string                script, error;
    REQUIRE(build_afc_map_script({1}, lanes, four_tools, false, script, error));
    CHECK(script == "SET_MAP LANE=CANVAS_1 MAP=T0");
}

TEST_CASE("AFC refuses two filaments on one lane unless a lane may load several tools", "[MoonrakerToolMap]")
{
    std::string script, error;
    CHECK_FALSE(build_afc_map_script({2, 2}, identity_lanes(), four_tools, false, script, error));
    CHECK_FALSE(error.empty());

    error.clear();
    REQUIRE(build_afc_map_script({2, 2}, identity_lanes(), four_tools, true, script, error));
    CHECK(script == "SET_MAP LANE=lane3 MAP=T0\nSET_MAP LANE=lane3 MAP=T1");
}

TEST_CASE("AFC refuses a tray no lane loads", "[MoonrakerToolMap]")
{
    std::string script, error;
    CHECK_FALSE(build_afc_map_script({7}, identity_lanes(), four_tools, false, script, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("AFC refuses a filament beyond its tools", "[MoonrakerToolMap]")
{
    std::string script, error;
    CHECK_FALSE(build_afc_map_script({-1, -1, -1, -1, 0}, identity_lanes(), four_tools, false, script, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("AFC refuses a lane name that is not a single G-code word", "[MoonrakerToolMap]")
{
    const std::vector<AfcLane> lanes{{"lane1 MAP=T3\nM112", {"T0"}}, {"lane2", {"T1"}}};
    std::string                script, error;
    CHECK_FALSE(build_afc_map_script({0, 0}, lanes, {"T0", "T1"}, true, script, error));
    CHECK_FALSE(error.empty());
}

TEST_CASE("Happy Hare points each filament's tool at the gate picked for it", "[MoonrakerToolMap]")
{
    CHECK(build_happy_hare_map_script({3, -1, 3}) == "MMU_TTG_MAP TOOL=0 GATE=3 QUIET=1\nMMU_TTG_MAP TOOL=2 GATE=3 QUIET=1");
}
