#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/FilamentGroupUtils.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <cstddef>
#include <initializer_list>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::FilamentGroupUtils;

namespace {

PrintConfig printer_config(std::initializer_list<std::pair<const char *, const char *>> settings)
{
    PrintConfig config;
    for (const auto &[key, value] : settings)
        config.set_deserialize_strict(key, value);
    return config;
}

// Two tools with an AMS on each, as an H2D synced to the GUI.
PrintConfig h2d_config()
{
    return printer_config({{"nozzle_diameter", "0.4,0.4"},
                           {"extruder_type", "Direct Drive,Direct Drive"},
                           {"master_extruder_id", "2"},
                           {"extruder_ams_count", "1#0|4#1;1#0|4#2"}});
}

// Four toolheads with no AMS, as the Snapmaker U1.
PrintConfig u1_config() { return printer_config({{"nozzle_diameter", "0.4,0.4,0.4,0.4"}}); }

// The H3C's shape: one tool with nine nozzles that each keep their own filament, the AMS feeding the first.
MachineTopology h3c_topology(int ams_lanes)
{
    MachineTopology t;
    t.tools.push_back({false, 9, 0});
    for (int position = 0; position < 9; ++position)
        t.nozzles.push_back({0, 0.4, nvtStandard, true});
    if (ams_lanes > 0)
        t.material_units.push_back({ams_lanes, {0}, {}});
    return t;
}

} // namespace

TEST_CASE("A two-tool printer lists its tools and nozzles", "[MachineTopology]")
{
    const MachineTopology t = describe_topology(h2d_config(), false);

    REQUIRE(t.tools.size() == 2);
    REQUIRE(t.nozzles.size() == 2);
    CHECK(t.nozzles[1].tool == 1);
    CHECK_THAT(t.nozzles[1].diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
    CHECK_FALSE(t.nozzles[1].own_path);
    CHECK(t.tools[1].fed_nozzle == -1);
    // master_extruder_id is 1-based.
    CHECK(t.master_tool == 1);
    CHECK_FALSE(t.has_nozzle_rack());
}

TEST_CASE("Each tool holds the lanes of the AMS units on it", "[MachineTopology]")
{
    // Tool 0 has one four-lane AMS, tool 1 has two.
    const MachineTopology t = describe_topology(h2d_config(), false);

    CHECK(t.material_units.size() == 3);
    CHECK(t.own_lanes(0) == 4);
    CHECK(t.own_lanes(1) == 8);
    CHECK(t.lanes_reaching(0) == 4);
    CHECK(t.lanes_reaching(1) == 8);
}

TEST_CASE("A tool with no AMS has no material unit", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    // No units on tool 0, and zero four-lane units on tool 1.
    config.set_deserialize_strict("extruder_ams_count", ";4#0");
    const MachineTopology t = describe_topology(config, false);

    CHECK(t.material_units.empty());
    CHECK(t.own_lanes(0) == 0);
    CHECK(t.own_lanes(1) == 0);
}

TEST_CASE("A malformed AMS count entry adds no unit", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("extruder_ams_count", "4;abc#1|4#1");
    const MachineTopology t = describe_topology(config, false);

    CHECK(t.own_lanes(0) == 0);
    CHECK(t.own_lanes(1) == 4);
}

TEST_CASE("A single tool has no switch, whatever the project says", "[MachineTopology]")
{
    // One tool with an AMS, in a project that has has_filament_switcher set.
    const PrintConfig config = printer_config({{"nozzle_diameter", "0.4"}, {"extruder_ams_count", "4#1"}});
    const MachineTopology t = describe_topology(config, true);

    REQUIRE(t.material_units.size() == 1);
    CHECK(t.material_units[0].feeds == std::vector<int>{0});
    CHECK(t.own_lanes(0) == 4);
}

TEST_CASE("The filament switcher puts every unit behind it", "[MachineTopology]")
{
    const MachineTopology t = describe_topology(h2d_config(), true);

    // No unit feeds one tool alone, and every lane reaches both.
    CHECK(t.own_lanes(0) == 0);
    CHECK(t.own_lanes(1) == 0);
    CHECK(t.lanes_reaching(0) == 12);
    CHECK(t.lanes_reaching(1) == 12);
    for (const MachineTopology::MaterialUnit &unit : t.material_units)
        CHECK(unit.feeds == std::vector<int>{0, 1});
}

TEST_CASE("A nozzle rack lists each of its nozzles", "[MachineTopology]")
{
    // The H2C, with one nozzle on the left tool and a rack of six on the right.
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("extruder_max_nozzle_count", "1,6");
    const MachineTopology t = describe_topology(config, false);

    CHECK(t.tools[0].nozzle_positions == 1);
    CHECK(t.tools[1].nozzle_positions == 6);
    REQUIRE(t.nozzles.size() == 7);
    CHECK(t.nozzles[0].tool == 0);
    for (size_t n = 1; n < 7; ++n)
        CHECK(t.nozzles[n].tool == 1);
    CHECK(t.has_nozzle_rack());
}

TEST_CASE("Each tool of a toolchanger has no unit until its agent reports one", "[MachineTopology]")
{
    const MachineTopology t = describe_topology(u1_config(), false);

    REQUIRE(t.tools.size() == 4);
    CHECK(t.material_units.empty());
    CHECK(t.lanes_reaching(3) == 0);
}

TEST_CASE("Every tool gets its own AMS units, however many tools there are", "[MachineTopology]")
{
    // Three tools with an AMS each, and an entry for a tool the printer does not have.
    const PrintConfig config = printer_config({{"nozzle_diameter", "0.4,0.4,0.4"}, {"extruder_ams_count", "4#1;4#1;4#2;4#1"}});
    const MachineTopology t = describe_topology(config, false);

    CHECK(t.own_lanes(0) == 4);
    CHECK(t.own_lanes(1) == 4);
    CHECK(t.own_lanes(2) == 8);
    CHECK(t.material_units.size() == 4);
}

TEST_CASE("A tool the rack setting leaves nil holds one nozzle", "[MachineTopology]")
{
    const PrintConfig config = printer_config({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "nil"}});
    const MachineTopology t = describe_topology(config, false);

    CHECK(t.tools[0].nozzle_positions == 1);
    CHECK(t.nozzles.size() == 1);
    CHECK_FALSE(t.has_nozzle_rack());
}

TEST_CASE("A rack setting for a tool the printer does not have is no nozzle rack", "[MachineTopology]")
{
    const PrintConfig config = printer_config({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "1,6"}});

    CHECK_FALSE(describe_topology(config, false).has_nozzle_rack());
}

TEST_CASE("A tool's flow type and drive come from its settings", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("extruder_type", "Direct Drive,Bowden");
    config.set_deserialize_strict("nozzle_volume_type", "Standard,High Flow");
    const MachineTopology t = describe_topology(config, false);

    CHECK_FALSE(t.tools[0].bowden);
    CHECK(t.tools[1].bowden);
    CHECK(t.nozzles[0].flow_type == nvtStandard);
    CHECK(t.nozzles[1].flow_type == nvtHighFlow);
}

TEST_CASE("A reported unit's lanes go to the tools its lane feeds name", "[MachineTopology]")
{
    // One six-lane Box Turtle on a U1: two lanes to each of the first two toolheads, one to each of the others.
    ReportedCapabilities reported;
    reported.material_units.push_back({6, {0, 1, 2, 3}, {0, 0, 1, 1, 2, 3}});
    const MachineTopology t = describe_topology(u1_config(), false, &reported);

    CHECK(t.own_lanes(0) == 2);
    CHECK(t.own_lanes(1) == 2);
    CHECK(t.own_lanes(2) == 1);
    CHECK(t.lanes_reaching(3) == 1);
}

TEST_CASE("Reported units replace the AMS count and the switcher's reach", "[MachineTopology]")
{
    ReportedCapabilities reported;
    reported.material_units.push_back({4, {1}, {}});
    const MachineTopology t = describe_topology(h2d_config(), true, &reported);

    REQUIRE(t.material_units.size() == 1);
    CHECK(t.material_units[0].feeds == std::vector<int>{1});
    CHECK(t.own_lanes(0) == 0);
    CHECK(t.own_lanes(1) == 4);
}

TEST_CASE("Bambu's capacity rule counts the external spool only without an AMS", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("extruder_ams_count", "1#0|4#1;");

    CHECK(bambu_tool_capacities(describe_topology(config, false), false, 6) == std::vector<int>{4, 1});
}

TEST_CASE("The filament switcher lifts every tool to the filament count, with or without an AMS", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    CHECK(bambu_tool_capacities(describe_topology(config, true), true, 16) == std::vector<int>{16, 16});

    // A project saved with the switcher, opened where no AMS was synced.
    config.set_deserialize_strict("extruder_ams_count", ";");
    CHECK(bambu_tool_capacities(describe_topology(config, true), true, 6) == std::vector<int>{6, 6});
}

TEST_CASE("Nozzles that share their tool's filament have no capacity of their own", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("extruder_max_nozzle_count", "1,6");

    CHECK(nozzle_capacities(describe_topology(config, false), {4, 8}).empty());
}

TEST_CASE("On nozzles that keep their own filament, the fed nozzle holds the lanes and the spool", "[MachineTopology]")
{
    const std::vector<int> with_ams = nozzle_capacities(h3c_topology(4), {16, 1});
    REQUIRE(with_ams.size() == 9);
    CHECK(with_ams[0] == 5);
    for (size_t n = 1; n < 9; ++n)
        CHECK(with_ams[n] == 1);

    // Without an AMS the fed nozzle holds the external spool alone.
    CHECK(nozzle_capacities(h3c_topology(0), {16, 1})[0] == 1);
}

TEST_CASE("filament_map assigns the tools where the vendor, a rack or the printer says so", "[MachineTopology]")
{
    const MachineTopology u1     = describe_topology(u1_config(), false);
    const MachineTopology single = describe_topology(printer_config({{"nozzle_diameter", "0.4"}}), false);
    const MachineTopology rack   = describe_topology(printer_config({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "9"}}), false);

    // A Bambu printer, the X1C with one tool included.
    CHECK(filament_map_assigns_tools(single, true, false));
    // Another vendor's toolchanger, and an MMU3 on one tool.
    CHECK_FALSE(filament_map_assigns_tools(u1, false, false));
    CHECK_FALSE(filament_map_assigns_tools(single, false, false));
    // One tool with a rack, whatever the vendor.
    CHECK(filament_map_assigns_tools(rack, false, false));
    // A toolchanger that takes a filament_mapping.
    CHECK(filament_map_assigns_tools(u1, false, true));
}

TEST_CASE("A filament's nozzle is its mapped tool's where the map assigns tools", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("nozzle_diameter", "0.4,0.6");
    config.set_deserialize_strict("nozzle_volume_type", "Standard,High Flow");
    const MachineTopology  t   = describe_topology(config, false);
    const std::vector<int> map = {2, 1};

    // Filament 1 is on tool 2 by the map, and on tool 1 by its number when the map does not assign tools.
    CHECK_THAT(filament_nozzle(t, map, true, 1).diameter, Catch::Matchers::WithinAbs(0.6, 1e-9));
    CHECK(filament_nozzle(t, map, true, 1).flow_type == nvtHighFlow);
    CHECK_THAT(filament_nozzle(t, map, false, 1).diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
    // No filament, or one past the tools, reads the first tool.
    CHECK_THAT(filament_nozzle(t, map, false, 0).diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
    CHECK_THAT(filament_nozzle(t, map, false, 5).diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
}

TEST_CASE("A picked diameter replaces the tool's and takes the flow type of a nozzle of that size", "[MachineTopology]")
{
    MachineTopology t = h3c_topology(4);
    t.nozzles[3].diameter  = 0.6;
    t.nozzles[3].flow_type = nvtHighFlow;

    const NozzleKind picked = filament_nozzle(t, {1}, true, 1, 0.6);
    CHECK_THAT(picked.diameter, Catch::Matchers::WithinAbs(0.6, 1e-9));
    CHECK(picked.flow_type == nvtHighFlow);
    CHECK_THAT(filament_nozzle(t, {1}, true, 1).diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
}

TEST_CASE("A reporting printer's tool holds the lanes that reach it and its external spool", "[MachineTopology]")
{
    ReportedCapabilities reported;
    reported.material_units.push_back({6, {0, 1, 2, 3}, {0, 0, 1, 1, 2, 3}});
    const MachineTopology t = describe_topology(u1_config(), false, &reported);

    CHECK(reported_tool_capacities(t) == std::vector<int>{3, 3, 2, 2});
}

TEST_CASE("A lane-to-toolhead list such as 1,1,2,3,4 is one unit with a feed per lane", "[MachineTopology]")
{
    // Lanes 1 and 2 feed toolhead 1, and lanes 3 to 5 feed toolheads 2 to 4.
    ReportedCapabilities reported;
    reported.material_units.push_back({5, {0, 1, 2, 3}, {0, 0, 1, 2, 3}});
    reported.takes_filament_mapping = true;
    const MachineTopology t = describe_topology(u1_config(), false, &reported);

    CHECK(t.own_lanes(0) == 2);
    for (int toolhead = 1; toolhead < 4; ++toolhead)
        CHECK(t.own_lanes(toolhead) == 1);
    CHECK(filament_map_assigns_tools(t, false, reported.takes_filament_mapping));
    CHECK(reported_tool_capacities(t) == std::vector<int>{3, 2, 2, 2});
}
