#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/FilamentGroupUtils.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"

#include <cstddef>
#include <initializer_list>
#include <string>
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

DynamicPrintConfig dynamic_config(std::initializer_list<std::pair<const char *, const char *>> settings)
{
    DynamicPrintConfig config;
    for (const auto &[key, value] : settings)
        config.set_deserialize_strict(key, value);
    return config;
}

// Describes the printer from one config that holds both the static settings and the project keys.
MachineTopology describe(const ConfigBase &settings, bool has_filament_switcher = false, const ReportedCapabilities *reported = nullptr)
{
    DynamicPrintConfig full;
    full.apply(settings);
    if (has_filament_switcher)
        full.set_deserialize_strict("has_filament_switcher", "1");
    PrintConfig config;
    config.apply(full, true);
    return describe_topology(config, full, reported);
}

MachineTopology::Nozzle nozzle_at(int tool, int addr_id, bool installed, double diameter, NozzleVolumeType flow_type)
{
    MachineTopology::Nozzle nozzle;
    nozzle.tool      = tool;
    nozzle.addr_id   = addr_id;
    nozzle.installed = installed;
    nozzle.diameter  = diameter;
    nozzle.flow_type = flow_type;
    return nozzle;
}

// The H3C's nine docks: 0.6 High Flow at addr_id 1 and 3, the TPU285 hotend at 7, a 0.2 at 8, 0.4 Standard elsewhere.
constexpr double           H3C_DIAMETERS[9] = {0.4, 0.6, 0.4, 0.6, 0.4, 0.4, 0.4, 0.4, 0.2};
const NozzleVolumeType     H3C_FLOWS[9]     = {nvtStandard, nvtHighFlow, nvtStandard, nvtHighFlow, nvtStandard,
                                               nvtStandard, nvtStandard, nvtTPU285,   nvtStandard};

// The H3C's nine lanes, each feeding the dock of its number on the only toolhead.
constexpr const char *H3C_LANE_FEEDS = "1:1,1:2,1:3,1:4,1:5,1:6,1:7,1:8,1:9";

// One Hybrid tool with nine docks, the TPU285 hotend at addr_id 7, the AMS on the hotend at 0 and a lane per dock in
// lane_feeds, as an H3C profile describes it.
DynamicPrintConfig h3c_config()
{
    return dynamic_config({{"nozzle_diameter", "0.4"},
                           {"extruder_max_nozzle_count", "9"},
                           {"handle_hotend_as_extruder", "1"},
                           {"nozzle_volume_type", "Hybrid"},
                           {"default_nozzle_volume_type", "Standard,Standard,Standard,Standard,Standard,Standard,Standard,TPU285,Standard"},
                           {"ams_nozzle_idx", "0"},
                           {"lane_feeds", H3C_LANE_FEEDS}});
}

// The keys the rack sync writes for the H3C's nozzles, without the one at empty_dock (an addr_id) when it is not negative.
DynamicPrintConfig rack_keys(int empty_dock = -1)
{
    std::string types, diameters, slots;
    int         count = 0;
    for (int addr = 0; addr < 9; ++addr) {
        if (addr == empty_dock)
            continue;
        const char *separator = count++ == 0 ? "" : ",";
        types += separator + get_nozzle_volume_type_string(H3C_FLOWS[addr]);
        diameters += separator + std::to_string(H3C_DIAMETERS[addr]);
        slots += separator + std::to_string(addr);
    }
    DynamicPrintConfig keys;
    keys.set_deserialize_strict("extruder_nozzle_count", std::to_string(count));
    keys.set_deserialize_strict("extruder_nozzle_volume_type", types);
    keys.set_deserialize_strict("extruder_nozzle_diameter", diameters);
    keys.set_deserialize_strict("extruder_nozzle_slot", slots);
    return keys;
}

// h3c_config() with the keys the rack sync writes.
DynamicPrintConfig h3c_synced_config(int empty_dock = -1)
{
    DynamicPrintConfig config = h3c_config();
    config.apply(rack_keys(empty_dock));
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

// The U1 with lanes 1 and 2 on its first toolhead and lanes 3 to 5 on the others; a printer with no rack reads the list
// only without single extruder multi-material, which is on by default.
PrintConfig u1_lane_feeds_config()
{
    PrintConfig config = u1_config();
    config.set_deserialize_strict("single_extruder_multi_material", "0");
    config.set_deserialize_strict("lane_feeds", "1,1,2,3,4");
    return config;
}

// Two tools, the second holding six nozzles, with the given lane_feeds and no single extruder multi-material.
PrintConfig two_tool_rack_config(const char *lane_feeds)
{
    return printer_config({{"nozzle_diameter", "0.4,0.4"},
                           {"extruder_max_nozzle_count", "1,6"},
                           {"single_extruder_multi_material", "0"},
                           {"lane_feeds", lane_feeds}});
}

} // namespace

TEST_CASE("A two-tool printer lists its tools and nozzles", "[MachineTopology]")
{
    const MachineTopology t = describe(h2d_config(), false);

    REQUIRE(t.tools.size() == 2);
    REQUIRE(t.nozzles.size() == 2);
    CHECK(t.nozzles[1].tool == 1);
    CHECK_THAT(t.nozzles[1].diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
    // master_extruder_id is 1-based.
    CHECK(t.master_tool == 1);
    CHECK_FALSE(t.has_nozzle_rack());
}

TEST_CASE("Each tool holds the lanes of the AMS units on it", "[MachineTopology]")
{
    // Tool 0 has one four-lane AMS, tool 1 has two.
    const MachineTopology t = describe(h2d_config(), false);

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
    const MachineTopology t = describe(config, false);

    CHECK(t.material_units.empty());
    CHECK(t.own_lanes(0) == 0);
    CHECK(t.own_lanes(1) == 0);
}

TEST_CASE("A malformed AMS count entry adds no unit", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("extruder_ams_count", "4;abc#1|4#1");
    const MachineTopology t = describe(config, false);

    CHECK(t.own_lanes(0) == 0);
    CHECK(t.own_lanes(1) == 4);
}

TEST_CASE("A single tool has no switch, whatever the project says", "[MachineTopology]")
{
    // One tool with an AMS, in a project that has has_filament_switcher set.
    const PrintConfig config = printer_config({{"nozzle_diameter", "0.4"}, {"extruder_ams_count", "4#1"}});
    const MachineTopology t = describe(config, true);

    REQUIRE(t.material_units.size() == 1);
    CHECK(t.material_units[0].feeds == std::vector<int>{0});
    CHECK(t.own_lanes(0) == 4);
}

TEST_CASE("The filament switcher puts every unit behind it", "[MachineTopology]")
{
    const MachineTopology t = describe(h2d_config(), true);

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
    const MachineTopology t = describe(config, false);

    CHECK(t.tools[0].nozzle_positions == 1);
    CHECK(t.tools[1].nozzle_positions == 6);
    REQUIRE(t.nozzles.size() == 7);
    CHECK(t.nozzles[0].tool == 0);
    CHECK(t.nozzles[0].addr_id == 0);
    for (size_t n = 1; n < 7; ++n) {
        CHECK(t.nozzles[n].tool == 1);
        CHECK(t.nozzles[n].addr_id == int(n - 1));
        CHECK(t.nozzles[n].installed);
    }
    CHECK(t.has_nozzle_rack());
}

TEST_CASE("Each tool of a toolchanger has no unit until its agent reports one", "[MachineTopology]")
{
    const MachineTopology t = describe(u1_config(), false);

    REQUIRE(t.tools.size() == 4);
    CHECK(t.material_units.empty());
    CHECK(t.lanes_reaching(3) == 0);
}

TEST_CASE("Every tool gets its own AMS units, however many tools there are", "[MachineTopology]")
{
    // Three tools with an AMS each, and an entry for a tool the printer does not have.
    const PrintConfig config = printer_config({{"nozzle_diameter", "0.4,0.4,0.4"}, {"extruder_ams_count", "4#1;4#1;4#2;4#1"}});
    const MachineTopology t = describe(config, false);

    CHECK(t.own_lanes(0) == 4);
    CHECK(t.own_lanes(1) == 4);
    CHECK(t.own_lanes(2) == 8);
    CHECK(t.material_units.size() == 4);
}

TEST_CASE("A tool the rack setting leaves nil holds one nozzle", "[MachineTopology]")
{
    const PrintConfig config = printer_config({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "nil"}});
    const MachineTopology t = describe(config, false);

    CHECK(t.tools[0].nozzle_positions == 1);
    CHECK(t.nozzles.size() == 1);
    CHECK_FALSE(t.has_nozzle_rack());
}

TEST_CASE("A rack setting for a tool the printer does not have is no nozzle rack", "[MachineTopology]")
{
    const PrintConfig config = printer_config({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "1,6"}});

    CHECK_FALSE(describe(config, false).has_nozzle_rack());
}

TEST_CASE("A tool's flow type and drive come from its settings", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("extruder_type", "Direct Drive,Bowden");
    config.set_deserialize_strict("nozzle_volume_type", "Standard,High Flow");
    const MachineTopology t = describe(config, false);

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
    const MachineTopology t = describe(u1_config(), false, &reported);

    CHECK(t.own_lanes(0) == 2);
    CHECK(t.own_lanes(1) == 2);
    CHECK(t.own_lanes(2) == 1);
    CHECK(t.lanes_reaching(3) == 1);
}

TEST_CASE("Reported units replace the AMS count and the switcher's reach", "[MachineTopology]")
{
    ReportedCapabilities reported;
    reported.material_units.push_back({4, {1}, {}});
    const MachineTopology t = describe(h2d_config(), true, &reported);

    REQUIRE(t.material_units.size() == 1);
    CHECK(t.material_units[0].feeds == std::vector<int>{1});
    CHECK(t.own_lanes(0) == 0);
    CHECK(t.own_lanes(1) == 4);
}

TEST_CASE("Bambu's capacity rule counts the external spool only without an AMS", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("extruder_ams_count", "1#0|4#1;");

    CHECK(bambu_tool_capacities(describe(config, false), false, 6) == std::vector<int>{4, 1});
}

TEST_CASE("The filament switcher lifts every tool to the filament count, with or without an AMS", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    CHECK(bambu_tool_capacities(describe(config, true), true, 16) == std::vector<int>{16, 16});

    // A project saved with the switcher, opened where no AMS was synced.
    config.set_deserialize_strict("extruder_ams_count", ";");
    CHECK(bambu_tool_capacities(describe(config, true), true, 6) == std::vector<int>{6, 6});
}

TEST_CASE("filament_map assigns the tools where the vendor, a rack or the printer says so", "[MachineTopology]")
{
    const MachineTopology u1     = describe(u1_config(), false);
    const MachineTopology single = describe(printer_config({{"nozzle_diameter", "0.4"}}), false);
    const MachineTopology rack   = describe(printer_config({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "9"}}), false);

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

TEST_CASE("A printer config that no print has applied answers from the topology it describes", "[MachineTopology]")
{
    DynamicPrintConfig toolchanger;
    toolchanger.set_deserialize_strict({{"nozzle_diameter", "0.4,0.4,0.4,0.4"}});
    DynamicPrintConfig rack;
    rack.set_deserialize_strict({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "9"}});

    CHECK_FALSE(filament_map_assigns_tools(toolchanger, false, false));
    CHECK(filament_map_assigns_tools(toolchanger, true, false));
    CHECK(filament_map_assigns_tools(toolchanger, false, true));
    CHECK(filament_map_assigns_tools(rack, false, false));
}

TEST_CASE("An empty lane_feeds stands for a lane per toolhead only where filament N prints on toolhead N", "[MachineTopology]")
{
    const DynamicPrintConfig toolchanger = dynamic_config({{"nozzle_diameter", "0.4,0.4,0.4,0.4"}, {"single_extruder_multi_material", "0"}, {"lane_feeds", "1,1,2"}});
    const std::vector<LaneFeed> one_lane_each{{1, 0}, {2, 0}, {3, 0}, {4, 0}};
    CHECK(default_lane_feeds(toolchanger, false, false) == one_lane_each);
    CHECK(default_lane_feeds(toolchanger, true, false).empty());
    CHECK(default_lane_feeds(toolchanger, false, true).empty());

    const DynamicPrintConfig one_toolhead_rack = dynamic_config({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "9"}});
    CHECK(default_lane_feeds(one_toolhead_rack, false, false).empty());

    const DynamicPrintConfig two_toolheads_one_rack = dynamic_config({{"nozzle_diameter", "0.4,0.4"}, {"extruder_max_nozzle_count", "1,6"}, {"single_extruder_multi_material", "0"}});
    CHECK(default_lane_feeds(two_toolheads_one_rack, false, false) == std::vector<LaneFeed>{{1, 0}, {2, 0}});
    CHECK(default_lane_feeds(two_toolheads_one_rack, true, false).empty());
    CHECK(toolhead_positions(two_toolheads_one_rack) == std::vector<int>{1, 6});
}

TEST_CASE("A printer config answers as the topology it describes does, for each kind of printer", "[MachineTopology]")
{
    // The config version leaves out the topology where it cannot change the answer, which has to stay true of the rule.
    const DynamicPrintConfig config = GENERATE(
        dynamic_config({{"nozzle_diameter", "0.4"}}),                                                 // one tool
        dynamic_config({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "nil"}}),           // no count given
        dynamic_config({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "9"}}),             // a rack on its one tool, as the H3C
        dynamic_config({{"nozzle_diameter", "0.4,0.4"}, {"extruder_max_nozzle_count", "1,1"}}),       // two tools, as the H2D
        dynamic_config({{"nozzle_diameter", "0.4,0.4"}, {"extruder_max_nozzle_count", "1,6"}}),       // a rack on one of two tools, as the H2C
        dynamic_config({{"nozzle_diameter", "0.4,0.4,0.4,0.4"}}),                                     // a toolchanger
        // two tools and a toolchanger, whose lanes pick the tools
        dynamic_config({{"nozzle_diameter", "0.4,0.4"}, {"single_extruder_multi_material", "0"}, {"lane_feeds", "1,1,2"}}),
        dynamic_config({{"nozzle_diameter", "0.4,0.4,0.4,0.4"}, {"single_extruder_multi_material", "0"}, {"lane_feeds", "1,1,2,3,4"}}));
    const bool groups_filaments_onto_nozzles = GENERATE(false, true);
    const bool takes_filament_mapping        = GENERATE(false, true);
    CAPTURE(config.opt_serialize("nozzle_diameter"), config.has("lane_feeds"), groups_filaments_onto_nozzles, takes_filament_mapping);

    CHECK(filament_map_assigns_tools(config, groups_filaments_onto_nozzles, takes_filament_mapping) ==
          filament_map_assigns_tools(describe(config), groups_filaments_onto_nozzles, takes_filament_mapping));
}

TEST_CASE("A filament's nozzle is its mapped tool's where the map assigns tools", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("nozzle_diameter", "0.4,0.6");
    config.set_deserialize_strict("nozzle_volume_type", "Standard,High Flow");
    const MachineTopology  t   = describe(config, false);
    const std::vector<int> map = {2, 1};

    // Filament 1 is on tool 2 by the map, and on tool 1 by its number when the map does not assign tools.
    CHECK_THAT(filament_nozzle(t, map, true, 1).diameter, Catch::Matchers::WithinAbs(0.6, 1e-9));
    CHECK(filament_nozzle(t, map, true, 1).flow_type == nvtHighFlow);
    CHECK_THAT(filament_nozzle(t, map, false, 1).diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
    // No filament, or one past the tools, reads the first tool.
    CHECK_THAT(filament_nozzle(t, map, false, 0).diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
    CHECK_THAT(filament_nozzle(t, map, false, 5).diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
}

TEST_CASE("A reporting printer's tool holds the lanes that reach it and its external spool", "[MachineTopology]")
{
    ReportedCapabilities reported;
    reported.material_units.push_back({6, {0, 1, 2, 3}, {0, 0, 1, 1, 2, 3}});
    const MachineTopology t = describe(u1_config(), false, &reported);

    CHECK(reported_tool_capacities(t) == std::vector<int>{3, 3, 2, 2});
}

TEST_CASE("A lane-to-toolhead list such as 1,1,2,3,4 is one unit with a feed per lane", "[MachineTopology]")
{
    // Lanes 1 and 2 feed toolhead 1, and lanes 3 to 5 feed toolheads 2 to 4.
    ReportedCapabilities reported;
    reported.material_units.push_back({5, {0, 1, 2, 3}, {0, 0, 1, 2, 3}});
    reported.takes_filament_mapping = true;
    const MachineTopology t = describe(u1_config(), false, &reported);

    CHECK(t.own_lanes(0) == 2);
    for (int toolhead = 1; toolhead < 4; ++toolhead)
        CHECK(t.own_lanes(toolhead) == 1);
    CHECK(filament_map_assigns_tools(t, false, reported.takes_filament_mapping));
    CHECK(reported_tool_capacities(t) == std::vector<int>{3, 2, 2, 2});
}

TEST_CASE("A tool's nozzles are the report's when the report lists any, and the settings' for a tool it leaves out", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("extruder_max_nozzle_count", "1,6");
    ReportedCapabilities reported;
    reported.nozzles.push_back(nozzle_at(0, 0, true, 0.6, nvtHighFlow));
    const MachineTopology t = describe(config, false, &reported);

    REQUIRE(t.nozzles.size() == 7);
    CHECK(t.nozzles[0] == reported.nozzles[0]);
    for (size_t n = 1; n < 7; ++n) {
        CHECK(t.nozzles[n].tool == 1);
        CHECK(t.nozzles[n].addr_id == int(n - 1));
        CHECK_THAT(t.nozzles[n].diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
    }
}

TEST_CASE("A report's nozzles for a tool outside the printer are dropped", "[MachineTopology]")
{
    ReportedCapabilities reported;
    reported.nozzles.push_back(nozzle_at(9, 0, true, 0.4, nvtStandard));
    const MachineTopology t = describe(u1_config(), false, &reported);

    REQUIRE(t.nozzles.size() == 4);
    for (const MachineTopology::Nozzle &nozzle : t.nozzles)
        CHECK(nozzle.tool < 4);
}

TEST_CASE("The per-slot keys give each nozzle its dock, and an empty dock is not installed", "[MachineTopology]")
{
    // No empty dock, a middle one, the last one.
    const int empty_dock = GENERATE(-1, 4, 8);
    const MachineTopology t = describe(h3c_synced_config(empty_dock));

    REQUIRE(t.nozzles.size() == 9);
    for (int i = 0; i < 9; ++i) {
        const MachineTopology::Nozzle &nozzle = t.nozzles[size_t(i)];
        CHECK(nozzle.tool == 0);
        CHECK(nozzle.addr_id == i);
        CHECK(nozzle.installed == (i != empty_dock));
        if (i != empty_dock) {
            CHECK_THAT(nozzle.diameter, Catch::Matchers::WithinAbs(H3C_DIAMETERS[i], 1e-9));
            CHECK(nozzle.flow_type == H3C_FLOWS[i]);
        }
    }
}

TEST_CASE("A position the per-slot keys do not name holds no hotend", "[MachineTopology]")
{
    const auto [slots, named] = GENERATE(table<const char *, std::vector<int>>({
        {"0,2", {0, 2}},
        {"", {0, 1}},
        {"7,8", {7, 8}},
    }));
    DynamicPrintConfig config = h3c_config();
    config.set_deserialize_strict("extruder_nozzle_count", "2");
    config.set_deserialize_strict("extruder_nozzle_volume_type", "Standard,High Flow");
    config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.6");
    if (*slots != '\0')
        config.set_deserialize_strict("extruder_nozzle_slot", slots);
    const MachineTopology t = describe(config);

    REQUIRE(t.nozzles.size() == 9);
    for (int i = 0; i < 9; ++i)
        CHECK(t.nozzles[size_t(i)].installed == (i == named[0] || i == named[1]));
    CHECK(t.nozzles[size_t(named[0])].flow_type == nvtStandard);
    CHECK(t.nozzles[size_t(named[1])].flow_type == nvtHighFlow);
}

TEST_CASE("The per-slot keys are ignored without handle_hotend_as_extruder", "[MachineTopology]")
{
    DynamicPrintConfig config = h3c_synced_config();
    config.set_deserialize_strict("handle_hotend_as_extruder", "0");
    config.set_deserialize_strict("default_nozzle_volume_type", "Standard");
    const MachineTopology t = describe(config);

    REQUIRE(t.nozzles.size() == 9);
    for (const MachineTopology::Nozzle &nozzle : t.nozzles) {
        CHECK_THAT(nozzle.diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
        CHECK(nozzle.flow_type == nvtHybrid);
        CHECK(nozzle.installed);
    }
}

TEST_CASE("Per-slot keys that disagree with each other, or the printer, are ignored", "[MachineTopology]")
{
    // count, volume types, diameters, slots
    const auto [count, types, diameters, slots] = GENERATE(table<const char *, const char *, const char *, const char *>({
        {"3", "Standard,High Flow", "0.4,0.6,0.4", ""},
        {"1", "Standard", "", ""},
        {"2", "Standard,High Flow", "0.4,0.6", "0,9"},
        {"2", "Standard,High Flow", "0.4,0.6", "3,3"},
        {"2", "Standard,High Flow", "0.4,0.6", "-1,2"},
        {"2,2", "Standard,High Flow,Standard,High Flow", "0.4,0.6,0.4,0.6", ""},
        {"10", "Standard,Standard,Standard,Standard,Standard,Standard,Standard,Standard,Standard,Standard",
         "0.4,0.4,0.4,0.4,0.4,0.4,0.4,0.4,0.4,0.4", ""},
    }));
    DynamicPrintConfig config = h3c_config();
    config.set_deserialize_strict("extruder_nozzle_count", count);
    config.set_deserialize_strict("extruder_nozzle_volume_type", types);
    config.set_deserialize_strict("extruder_nozzle_diameter", diameters);
    config.set_deserialize_strict("extruder_nozzle_slot", slots);
    const MachineTopology t = describe(config);

    // The profile's per-position flow types answer, so no key set was taken.
    REQUIRE(t.nozzles.size() == 9);
    CHECK(t.nozzles[7].flow_type == nvtTPU285);
}

TEST_CASE("A rack saved on an H3C is ignored on an H2D", "[MachineTopology]")
{
    const char *flag = GENERATE("0", "1");
    DynamicPrintConfig config;
    config.apply(h2d_config());
    config.apply(rack_keys());
    config.set_deserialize_strict("handle_hotend_as_extruder", flag);
    const MachineTopology t = describe(config);

    // Each tool has one position, so no dock fits.
    REQUIRE(t.nozzles.size() == 2);
    CHECK(t.nozzles[0].tool == 0);
    CHECK(t.nozzles[1].tool == 1);
}

TEST_CASE("The profile's mixed defaults answer unless the tool has counts of a concrete type", "[MachineTopology]")
{
    // tool type, extruder_nozzle_stats, the flow type of every position but 7, whether position 7 is the TPU285 hotend
    const auto [tool_type, stats, flow, tpu_at_7] = GENERATE(table<const char *, const char *, NozzleVolumeType, bool>({
        {"Hybrid", "", nvtStandard, true},
        {"Hybrid", "Standard#9", nvtStandard, true},
        {"Hybrid", "Standard#7|High Flow#2", nvtStandard, true},
        {"Standard", "", nvtStandard, true},
        {"Standard", "Standard#9", nvtStandard, false},
        {"High Flow", "High Flow#9", nvtHighFlow, false},
    }));
    DynamicPrintConfig config = h3c_config();
    config.set_deserialize_strict("nozzle_volume_type", tool_type);
    config.set_deserialize_strict("extruder_nozzle_stats", stats);
    const MachineTopology t = describe(config);

    REQUIRE(t.nozzles.size() == 9);
    for (int i = 0; i < 9; ++i) {
        const MachineTopology::Nozzle &nozzle = t.nozzles[size_t(i)];
        CHECK(nozzle.addr_id == i);
        CHECK(nozzle.installed);
        CHECK_THAT(nozzle.diameter, Catch::Matchers::WithinAbs(0.4, 1e-9));
        CHECK(nozzle.flow_type == (tpu_at_7 && i == 7 ? nvtTPU285 : flow));
    }
}

TEST_CASE("The profile's mixed defaults answer only on a one-toolhead printer", "[MachineTopology]")
{
    const MachineTopology t = describe(dynamic_config(
        {{"nozzle_diameter", "0.4,0.4"},
         {"extruder_max_nozzle_count", "1,6"},
         {"nozzle_volume_type", "Standard,Hybrid"},
         {"default_nozzle_volume_type", "Standard,Standard,Standard,Standard,Standard,TPU285,Standard"},
         {"extruder_nozzle_stats", ";Standard#4|High Flow#2"}}));

    std::vector<NozzleVolumeType> second_tool;
    for (const MachineTopology::Nozzle &nozzle : t.nozzles)
        if (nozzle.tool == 1)
            second_tool.push_back(nozzle.flow_type);
    CHECK(second_tool == std::vector<NozzleVolumeType>{nvtStandard, nvtStandard, nvtStandard, nvtStandard, nvtHighFlow, nvtHighFlow});
}

TEST_CASE("The per-slot keys are used before the profile's defaults", "[MachineTopology]")
{
    const MachineTopology t = describe(h3c_synced_config());

    CHECK(t.nozzles[1].flow_type == nvtHighFlow);
    CHECK_THAT(t.nozzles[1].diameter, Catch::Matchers::WithinAbs(0.6, 1e-9));
    CHECK_THAT(t.nozzles[8].diameter, Catch::Matchers::WithinAbs(0.2, 1e-9));
}

TEST_CASE("Uniform profile defaults keep the tool's own flow type", "[MachineTopology]")
{
    const MachineTopology t = describe(dynamic_config({{"nozzle_diameter", "0.4,0.4"},
                                                       {"extruder_max_nozzle_count", "1,6"},
                                                       {"nozzle_volume_type", "Standard,High Flow"},
                                                       {"default_nozzle_volume_type", "Standard,High Flow"}}));

    REQUIRE(t.nozzles.size() == 7);
    for (size_t n = 1; n < 7; ++n)
        CHECK(t.nozzles[n].flow_type == nvtHighFlow);
}

TEST_CASE("The nozzle stats give each tool its counts at the tool's size, in flow type order", "[MachineTopology]")
{
    const MachineTopology t = describe(dynamic_config({{"nozzle_diameter", "0.4,0.4"},
                                                       {"extruder_max_nozzle_count", "1,6"},
                                                       {"nozzle_volume_type", "Standard,Hybrid"},
                                                       {"extruder_nozzle_stats", ";High Flow#2|Standard#2"}}));

    REQUIRE(t.nozzles.size() == 5);
    CHECK(t.nozzles[0].tool == 0);
    const std::vector<NozzleVolumeType> flows = {nvtStandard, nvtStandard, nvtHighFlow, nvtHighFlow};
    for (size_t n = 0; n < flows.size(); ++n) {
        CHECK(t.nozzles[n + 1].tool == 1);
        CHECK(t.nozzles[n + 1].addr_id == int(n));
        CHECK(t.nozzles[n + 1].flow_type == flows[n]);
    }
}

TEST_CASE("A tool that is not Hybrid takes only its own flow type from the stats, and a zero or missing count gives no nozzle", "[MachineTopology]")
{
    // nozzle_volume_type, extruder_nozzle_stats, the flow types of tool 1
    const auto [tool_types, stats, flows] = GENERATE(table<const char *, const char *, std::vector<NozzleVolumeType>>({
        {"Standard,Standard", ";Standard#2|High Flow#4", {nvtStandard, nvtStandard}},
        {"Standard,High Flow", ";Standard#3", {}},
        {"Standard,Hybrid", ";Standard#0|High Flow#3", {nvtHighFlow, nvtHighFlow, nvtHighFlow}},
        {"Standard,Hybrid", ";Standard#-1", {}},
    }));
    const MachineTopology t = describe(dynamic_config({{"nozzle_diameter", "0.4,0.4"},
                                                       {"extruder_max_nozzle_count", "1,6"},
                                                       {"nozzle_volume_type", tool_types},
                                                       {"extruder_nozzle_stats", stats}}));

    std::vector<NozzleVolumeType> tool_flows;
    for (const MachineTopology::Nozzle &nozzle : t.nozzles)
        if (nozzle.tool == 1)
            tool_flows.push_back(nozzle.flow_type);
    CHECK(tool_flows == flows);
}

TEST_CASE("A rack's lane_feeds gives a lane for each dock", "[MachineTopology]")
{
    const MachineTopology t = describe(h3c_config());

    REQUIRE(t.material_units.size() == 1);
    CHECK(t.material_units[0].lane_count == 9);
    CHECK(t.material_units[0].feeds == std::vector<int>{0});
    CHECK(t.material_units[0].lane_feeds == std::vector<int>(9, 0));
    CHECK(t.material_units[0].lane_nozzles == std::vector<int>{0, 1, 2, 3, 4, 5, 6, 7, 8});
    for (int addr = 0; addr < 9; ++addr)
        CHECK(t.lanes_feeding(0, addr) == 1);
    CHECK(t.lanes_feeding(0, 9) == 0);
    CHECK(t.feeds_each_nozzle(0));
    CHECK(bambu_tool_capacities(t, false, 6) == std::vector<int>{1, 1});
    CHECK(reported_tool_capacities(t) == std::vector<int>{1, 1});
}

TEST_CASE("A blank or malformed lane_feeds gives no unit", "[MachineTopology]")
{
    const char *text = GENERATE("", "   ", "1:10", "1:0", "2:1", "1:1,1:10", "1:1,x");
    DynamicPrintConfig config = h3c_config();
    config.set_deserialize_strict("lane_feeds", text);
    const MachineTopology t = describe(config);

    CAPTURE(text);
    CHECK(t.material_units.empty());
    CHECK_FALSE(t.feeds_each_nozzle(0));
}

TEST_CASE("lane_feeds gives its unit with or without handle_hotend_as_extruder", "[MachineTopology]")
{
    const char *flag = GENERATE("0", "1");
    DynamicPrintConfig config = h3c_config();
    config.set_deserialize_strict("handle_hotend_as_extruder", flag);
    const MachineTopology t = describe(config);

    CAPTURE(flag);
    REQUIRE(t.material_units.size() == 1);
    CHECK(t.material_units[0].lane_count == 9);
}

TEST_CASE("lane_feeds is read on a rack, and on two or more toolheads without single extruder multi-material", "[MachineTopology]")
{
    // The nozzle diameters, the positions of the tools, single extruder multi-material, lane_feeds, and whether a unit results.
    const auto [diameters, positions, semm, text, has_unit] = GENERATE(table<const char *, const char *, const char *, const char *, bool>({
        {"0.4", "1", "0", "1,1", false},                       // one toolhead with one nozzle
        {"0.4,0.4,0.4,0.4", "1", "1", "1,1,2,3,4", false},     // four toolheads under single extruder multi-material
        {"0.4,0.4,0.4,0.4", "1", "0", "1,1,2,3,4", true},      // four toolheads
        {"0.4", "9", "1", H3C_LANE_FEEDS, true},                // a rack under single extruder multi-material
        {"0.4", "9", "0", H3C_LANE_FEEDS, true},                // a rack
        {"0.4", "9", "0", "1,1,1", true},                       // a rack with a list of plain entries
        {"0.4,0.4", "1,6", "1", "1,2", true},                   // a rack on one of two toolheads, under single extruder multi-material
    }));
    CAPTURE(diameters, semm, text);
    const MachineTopology t = describe(printer_config({{"nozzle_diameter", diameters},
                                                       {"extruder_max_nozzle_count", positions},
                                                       {"single_extruder_multi_material", semm},
                                                       {"lane_feeds", text}}));

    CHECK(t.material_units.empty() == !has_unit);
}

TEST_CASE("The lane_feeds of an IDEX or IQEX printer does not pick its tools", "[MachineTopology]")
{
    const PrintConfig config = printer_config({{"nozzle_diameter", "0.4,0.4"},
                                               {"single_extruder_multi_material", "0"},
                                               {"is_imex", "1"},
                                               {"lane_feeds", "1,1,2"}});

    CHECK(configured_lane_feeds(config).empty());
    CHECK_FALSE(filament_map_assigns_tools(describe(config), false, false));
}

TEST_CASE("The filament map dialog is for two tools or a one-tool rack, unless the lanes fix the tools", "[MachineTopology]")
{
    // The nozzle diameters, the positions of the tools, lane_feeds, whether the slicer groups filaments onto nozzles, and
    // whether the dialog shows.
    const auto [diameters, positions, lanes, groups, shows] = GENERATE(table<const char *, const char *, const char *, bool, bool>({
        {"0.4,0.4", "1", "", true, true},           // two tools
        {"0.4,0.4", "1", "1,2", true, false},       // two tools with a lane for each
        {"0.4,0.4", "1,6", "", true, true},         // a rack on one of two tools
        {"0.4,0.4", "1,6", "1,2:1", true, false},   // the same with lanes that pick the tools
        {"0.4,0.4", "1", "", false, false},         // a toolchanger
        {"0.4,0.4", "1", "1,2", false, false},      // a toolchanger with a lane for each tool
        {"0.4", "9", "", false, true},              // a one-tool rack
        {"0.4", "9", H3C_LANE_FEEDS, true, true},   // a one-tool rack with a lane for each hotend
        {"0.4", "1", "", true, false},              // one tool with one nozzle
        {"0.4,0.4,0.4,0.4", "1", "", true, false},  // four tools
    }));
    CAPTURE(diameters, positions, lanes, groups);
    DynamicPrintConfig config;
    config.apply(printer_config({{"nozzle_diameter", diameters},
                                 {"extruder_max_nozzle_count", positions},
                                 {"single_extruder_multi_material", "0"},
                                 {"lane_feeds", lanes}}));

    CHECK(shows_filament_map(config, groups, false) == shows);
}

TEST_CASE("A list of plain entries on a one-toolhead rack gives lanes that name no nozzle", "[MachineTopology]")
{
    DynamicPrintConfig config = h3c_config();
    config.set_deserialize_strict("lane_feeds", "1,1,1");
    const MachineTopology t = describe(config);

    REQUIRE(t.material_units.size() == 1);
    CHECK(t.material_units[0].lane_feeds == std::vector<int>(3, 0));
    CHECK(t.material_units[0].lane_nozzles.empty());
    CHECK(t.own_lanes(0) == 3);
    CHECK_FALSE(t.feeds_each_nozzle(0));
}

TEST_CASE("A mixed list gives -1 where no position is named", "[MachineTopology]")
{
    const MachineTopology t = describe(two_tool_rack_config("1,2:3,2:1"));

    REQUIRE(t.material_units.size() == 1);
    const MachineTopology::MaterialUnit &unit = t.material_units[0];
    CHECK(unit.lane_feeds == std::vector<int>{0, 1, 1});
    CHECK(unit.lane_nozzles == std::vector<int>{-1, 2, 0});
    CHECK(unit.feeds == std::vector<int>{0, 1});
    CHECK(t.lanes_feeding(1, 2) == 1);
    CHECK(t.lanes_feeding(1, 0) == 1);
    CHECK(t.lanes_feeding(0, 0) == 0);
}

TEST_CASE("A toolhead's lanes add capacity unless they name two or more of its nozzles", "[MachineTopology]")
{
    // lane_feeds, then the lanes that count for the first and the second toolhead.
    const auto [text, first, second] = GENERATE(table<const char *, int, int>({
        {"1,1,2:2,2:2", 2, 2},
        {"1,1,2:1", 2, 1},
        {"1,2:3,2:1", 1, 0},
        {"1,2:1,2:2,2", 1, 1},
    }));
    CAPTURE(text);
    const MachineTopology t = describe(two_tool_rack_config(text));

    CHECK(t.own_lanes(0) == first);
    CHECK(t.own_lanes(1) == second);
    CHECK(t.lanes_reaching(0) == first);
    CHECK(t.lanes_reaching(1) == second);
}

TEST_CASE("A position past the toolhead's positions, or on a toolhead that holds one nozzle, voids the list", "[MachineTopology]")
{
    const char *text = GENERATE("2:7", "1:2", "3:1", "1:1", "1:1,2:1");
    CAPTURE(text);
    CHECK(describe(two_tool_rack_config(text)).material_units.empty());

    PrintConfig u1 = u1_lane_feeds_config();
    u1.set_deserialize_strict("lane_feeds", "1:1,1:1,2:1,3:1,4:1");
    CHECK(describe(u1).material_units.empty());

    const MachineTopology t = describe(two_tool_rack_config("2:6"));
    REQUIRE(t.material_units.size() == 1);
    CHECK(t.material_units[0].lane_nozzles == std::vector<int>{5});
}

TEST_CASE("On a toolchanger the extruder_ams_count units come after the lane_feeds unit and name no nozzle", "[MachineTopology]")
{
    DynamicPrintConfig config;
    config.apply(u1_lane_feeds_config());
    config.set_deserialize_strict("extruder_ams_count", "4#1;;;");
    config.set_deserialize_strict("ams_nozzle_idx", "2");
    const MachineTopology t = describe(config);

    REQUIRE(t.material_units.size() == 2);
    CHECK(t.material_units[0].lane_count == 5);
    CHECK(t.material_units[1].feeds == std::vector<int>{0});
    CHECK(t.material_units[1].lane_nozzles.empty());
}

TEST_CASE("The filament switcher puts the extruder_ams_count units behind it and leaves the lane_feeds unit alone", "[MachineTopology]")
{
    PrintConfig config = u1_config();
    config.set_deserialize_strict("single_extruder_multi_material", "0");
    config.set_deserialize_strict("lane_feeds", "1,1,2");
    config.set_deserialize_strict("extruder_ams_count", "4#1;;;");
    const MachineTopology t = describe(config, true);

    REQUIRE(t.material_units.size() == 2);
    CHECK(t.material_units[0].feeds == std::vector<int>{0, 1});
    CHECK(t.material_units[0].lane_feeds == std::vector<int>{0, 0, 1});
    CHECK(t.material_units[1].feeds == std::vector<int>{0, 1, 2, 3});
}

TEST_CASE("The lane_feeds unit takes part in equality", "[MachineTopology]")
{
    const MachineTopology t = describe(h3c_config());
    REQUIRE(t.material_units.size() == 1);

    MachineTopology other = t;
    CHECK(other == t);
    other.material_units[0].lane_feeds[0] = 1;
    CHECK_FALSE(other == t);
    other = t;
    other.material_units[0].lane_nozzles[0] = 5;
    CHECK_FALSE(other == t);
}

TEST_CASE("lane_feeds such as 1,1,2,3,4 describes the unit a printer reports for that wiring", "[MachineTopology]")
{
    const MachineTopology t = describe(u1_lane_feeds_config());

    REQUIRE(t.material_units.size() == 1);
    CHECK(t.material_units.front() == MachineTopology::MaterialUnit{5, {0, 1, 2, 3}, {0, 0, 1, 2, 3}});
    CHECK(t.own_lanes(0) == 2);
    CHECK(t.own_lanes(3) == 1);
    // Nothing reports, so the grouping counts the lanes of each toolhead.
    CHECK(bambu_tool_capacities(t, false, 5) == std::vector<int>{2, 1, 1, 1});
}

TEST_CASE("A reported unit wins over lane_feeds, and an unusable lane_feeds adds no unit", "[MachineTopology]")
{
    PrintConfig config = u1_lane_feeds_config();
    ReportedCapabilities reported;
    reported.material_units.push_back({6, {0, 1, 2, 3}, {0, 0, 1, 1, 2, 3}});
    CHECK(describe(config, false, &reported).material_units == reported.material_units);

    // A toolhead the printer does not have, and a single extruder multi-material printer.
    config.set_deserialize_strict("lane_feeds", "1,1,2,3,5");
    CHECK(describe(config).material_units.empty());
    config.set_deserialize_strict("lane_feeds", "1,1,2,3,4");
    config.set_deserialize_strict("single_extruder_multi_material", "1");
    CHECK(describe(config).material_units.empty());
}

TEST_CASE("lane_feeds in a printer config that no print has applied makes filament_map assign the tools", "[MachineTopology]")
{
    DynamicPrintConfig toolchanger;
    toolchanger.set_deserialize_strict({{"nozzle_diameter", "0.4,0.4,0.4,0.4"}, {"single_extruder_multi_material", "0"}, {"lane_feeds", "1,1,2,3,4"}});
    CHECK(filament_map_assigns_tools(toolchanger, false, false));

    toolchanger.set_deserialize_strict("lane_feeds", "");
    CHECK_FALSE(filament_map_assigns_tools(toolchanger, false, false));
}

TEST_CASE("Lanes pick the tools where a unit lists the tool of each lane on a printer with several tools", "[MachineTopology]")
{
    const MachineTopology lane_fed = describe(u1_lane_feeds_config());
    CHECK(lane_fed.lanes_pick_tools());
    CHECK(filament_map_assigns_tools(lane_fed, false, false));

    // A printer that reports such a unit and takes no filament_mapping.
    ReportedCapabilities reported;
    reported.material_units.push_back({6, {0, 1, 2, 3}, {0, 0, 1, 1, 2, 3}});
    const MachineTopology reporting = describe(u1_config(), false, &reported);
    CHECK(reporting.lanes_pick_tools());
    CHECK(filament_map_assigns_tools(reporting, false, false));

    // The same unit on one tool, AMS units that each feed a whole tool, and no unit.
    MachineTopology single = describe(printer_config({{"nozzle_diameter", "0.4"}}));
    single.material_units = lane_fed.material_units;
    CHECK_FALSE(single.lanes_pick_tools());
    CHECK_FALSE(describe(h2d_config()).lanes_pick_tools());
    CHECK_FALSE(describe(u1_config()).lanes_pick_tools());
}

TEST_CASE("lane_feeds_text writes the units a printer reports as the lane_feeds setting", "[MachineTopology]")
{
    CHECK(lane_feeds_text({lane_fed_unit({0, 0, 1, 2, 3})}, 4) == "1,1,2,3,4");
    // A unit that feeds one tool gives that tool to each of its lanes.
    CHECK(lane_feeds_text({{2, {1}, {}}, lane_fed_unit({0, 3})}, 4) == "2,2,1,4");

    // A lane with no known tool, a tool the printer does not have, or a unit behind a switch.
    CHECK(lane_feeds_text({lane_fed_unit({0, -1, 1})}, 4).empty());
    CHECK(lane_feeds_text({lane_fed_unit({0, 0, 4})}, 4).empty());
    CHECK(lane_feeds_text({{4, {0, 1}, {}}}, 4).empty());
}

TEST_CASE("configured_lane_feeds gives each lane's toolhead only where the lanes pick the tools", "[MachineTopology]")
{
    PrintConfig u1 = u1_lane_feeds_config();
    CHECK(configured_lane_feeds(u1) == std::vector<int>{1, 1, 2, 3, 4});
    u1.set_deserialize_strict("lane_feeds", "");
    CHECK(configured_lane_feeds(u1).empty());
    CHECK(configured_lane_feeds(two_tool_rack_config("1,2:1,2:2")) == std::vector<int>{1, 2, 2});

    // An extruder_ams_count unit after the lane unit, on one toolhead or behind the filament switcher, adds no lane.
    DynamicPrintConfig with_ams;
    with_ams.apply(u1_lane_feeds_config());
    with_ams.set_deserialize_strict("extruder_ams_count", "4#1;;;");
    CHECK(configured_lane_feeds(with_ams) == std::vector<int>{1, 1, 2, 3, 4});
    with_ams.set_deserialize_strict("has_filament_switcher", "1");
    CHECK(configured_lane_feeds(with_ams) == std::vector<int>{1, 1, 2, 3, 4});

    // A one-toolhead rack: nothing is pinned.
    DynamicPrintConfig rack = h3c_config();
    rack.set_deserialize_strict("filament_diameter", "1.75,1.75,1.75");
    rack.set_key_value("filament_map", new ConfigOptionInts{3, 2, 1});
    rack.set_key_value("filament_map_mode", new ConfigOptionEnum<FilamentMapMode>(fmmAutoForFlush));
    CHECK(configured_lane_feeds(rack).empty());
    CHECK_FALSE(apply_lane_feeds(rack));
    CHECK(rack.option<ConfigOptionInts>("filament_map")->values == std::vector<int>{3, 2, 1});
    CHECK(rack.option("filament_map_mode")->getInt() == int(fmmAutoForFlush));
}

TEST_CASE("A lane-fed unit lists each tool its lanes feed once", "[MachineTopology]")
{
    CHECK(lane_fed_unit({2, 0, 0, -1}) == MachineTopology::MaterialUnit{4, {0, 2}, {2, 0, 0, -1}});
}

TEST_CASE("An AMS on a one-tool rack feeds the hotend ams_nozzle_idx names", "[MachineTopology]")
{
    const char *index = GENERATE("2", "-1", "9");
    DynamicPrintConfig config = h3c_config();
    config.set_deserialize_strict("extruder_ams_count", "4#1");
    config.set_deserialize_strict("ams_nozzle_idx", index);
    const MachineTopology t = describe(config);

    REQUIRE(t.material_units.size() == 2);
    CHECK(t.material_units[0].lane_count == 9);
    CHECK(t.material_units[1].lane_count == 4);
    if (std::string(index) == "2") {
        CHECK(t.material_units[1].lane_nozzles == std::vector<int>{2, 2, 2, 2});
        CHECK(t.lanes_feeding(0, 2) == 5);
        CHECK(t.lanes_feeding(0, 0) == 1);
    } else {
        CHECK(t.material_units[1].lane_nozzles.empty());
    }
}

TEST_CASE("The extruder_ams_count units take their hotend from ams_nozzle_idx whatever the full config's AMS count says", "[MachineTopology]")
{
    DynamicPrintConfig full = h3c_config();
    full.set_deserialize_strict("ams_nozzle_idx", "2");
    full.set_deserialize_strict("extruder_ams_count", "");
    PrintConfig config;
    config.apply(full, true);
    config.set_deserialize_strict("extruder_ams_count", "4#1");
    const MachineTopology t = describe_topology(config, full);

    REQUIRE(t.material_units.size() == 2);
    CHECK(t.material_units[1].lane_nozzles == std::vector<int>{2, 2, 2, 2});
}

TEST_CASE("An extruder_ams_count above the filament limit is read as the limit", "[MachineTopology]")
{
    // extruder_ams_count, then the lanes of each of its units and the number of them.
    const auto [text, lanes, units] = GENERATE(table<const char *, size_t, size_t>({
        {"100000#1", MAXIMUM_EXTRUDER_NUMBER, 1},
        {"4#100000", 4, MAXIMUM_EXTRUDER_NUMBER},
    }));
    CAPTURE(text);
    DynamicPrintConfig full = h3c_config();
    full.set_deserialize_strict("extruder_ams_count", text);
    PrintConfig config;
    config.apply(full, true);
    const MachineTopology t = describe_topology(config, full);

    REQUIRE(t.material_units.size() == 1 + units);
    CHECK(size_t(t.material_units.back().lane_count) == lanes);
    CHECK(t.material_units.back().lane_nozzles.size() == lanes);
}

TEST_CASE("A rack that shares one path has no lane for each nozzle", "[MachineTopology]")
{
    PrintConfig config = h2d_config();
    config.set_deserialize_strict("extruder_max_nozzle_count", "1,6");
    const MachineTopology t = describe(config);

    CHECK_FALSE(t.feeds_each_nozzle(1));
    CHECK(t.lanes_feeding(1, 0) == 0);
}

TEST_CASE("A rack's lanes add no capacity to the tool", "[MachineTopology]")
{
    DynamicPrintConfig config = h3c_config();
    CHECK(bambu_tool_capacities(describe(config), false, 6) == std::vector<int>{1, 1});

    config.set_deserialize_strict("extruder_ams_count", "4#1");
    const MachineTopology t = describe(config);
    CHECK(bambu_tool_capacities(t, false, 6) == std::vector<int>{4, 1});
    CHECK(t.own_lanes(0) == 4);
    CHECK(t.lanes_reaching(0) == 4);
}

TEST_CASE("A lane list read from a report passes through, and a report adds no unit of its own", "[MachineTopology]")
{
    ReportedCapabilities reported;
    reported.material_units.push_back({4, {0}, {}, {5, 5, 6, 6}});
    const MachineTopology t = describe(h3c_config(), false, &reported);

    CHECK(t.material_units == reported.material_units);
    CHECK(t.lanes_feeding(0, 6) == 2);
}

TEST_CASE("A lane's feed is read from its own tool when the unit's lanes go to different tools", "[MachineTopology]")
{
    ReportedCapabilities reported;
    reported.material_units.push_back({3, {0, 1}, {0, 1, 1}, {2, 3, 3}});
    const MachineTopology t = describe(h2d_config(), false, &reported);

    CHECK(t.lanes_feeding(0, 2) == 1);
    CHECK(t.lanes_feeding(1, 3) == 2);
    CHECK(t.lanes_feeding(0, 3) == 0);
}

TEST_CASE("A nozzle's addr_id and installed and a unit's lane_nozzles take part in equality", "[MachineTopology]")
{
    DynamicPrintConfig config = h3c_config();
    config.set_deserialize_strict("extruder_ams_count", "4#1");
    const MachineTopology t = describe(config);

    MachineTopology other = t;
    CHECK(other == t);
    other.nozzles[0].addr_id = 5;
    CHECK_FALSE(other == t);
    other = t;
    other.nozzles[0].installed = false;
    CHECK_FALSE(other == t);
    other = t;
    other.material_units[0].lane_nozzles[0] = 5;
    CHECK_FALSE(other == t);

    ReportedCapabilities a;
    ReportedCapabilities b;
    b.nozzles.push_back(nozzle_at(0, 0, true, 0.4, nvtStandard));
    CHECK_FALSE(a == b);
}

TEST_CASE("A filament's nozzle is the first installed nozzle of its tool", "[MachineTopology]")
{
    // The empty position 0 holds the tool's own 0.4 Standard, so only the installed nozzle at 1 gives 0.6 High Flow.
    DynamicPrintConfig config = h3c_config();
    config.set_deserialize_strict("extruder_nozzle_count", "2");
    config.set_deserialize_strict("extruder_nozzle_volume_type", "High Flow,Standard");
    config.set_deserialize_strict("extruder_nozzle_diameter", "0.6,0.4");
    config.set_deserialize_strict("extruder_nozzle_slot", "1,2");
    const MachineTopology t = describe(config);

    const NozzleKind kind = filament_nozzle(t, {}, false, 1);
    CHECK_THAT(kind.diameter, Catch::Matchers::WithinAbs(0.6, 1e-9));
    CHECK(kind.flow_type == nvtHighFlow);
}

TEST_CASE("A tool with no installed nozzle gives the kind of its first nozzle", "[MachineTopology]")
{
    // Neither reported position is installed, and both are 0.6 High Flow.
    ReportedCapabilities reported;
    reported.nozzles.push_back(nozzle_at(0, 0, false, 0.6, nvtHighFlow));
    reported.nozzles.push_back(nozzle_at(0, 1, false, 0.6, nvtHighFlow));
    const MachineTopology t = describe(h3c_config(), false, &reported);

    const NozzleKind kind = filament_nozzle(t, {}, false, 1);
    CHECK_THAT(kind.diameter, Catch::Matchers::WithinAbs(0.6, 1e-9));
    CHECK(kind.flow_type == nvtHighFlow);

    // A tool with no nozzle at all keeps the default kind.
    const NozzleKind none = filament_nozzle(MachineTopology{}, {}, false, 1);
    CHECK_THAT(none.diameter, Catch::Matchers::WithinAbs(NozzleKind{}.diameter, 1e-9));
    CHECK(none.flow_type == NozzleKind{}.flow_type);
}

TEST_CASE("A rack hotend holds a filament for every lane that feeds it", "[MachineTopology][MultiNozzle]")
{
    using MultiNozzleUtils::NozzleInfo;
    const std::vector<std::string> unsized(4);
    // Two docks on the only toolhead, no AMS.
    DynamicPrintConfig two_docks = dynamic_config({{"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "2"}, {"handle_hotend_as_extruder", "1"}});

    SECTION("lane_feeds names three lanes for the first hotend and one for the second")
    {
        two_docks.set_deserialize_strict("lane_feeds", "1:1,1:1,1:1,1:2");
        const MachineTopology   t    = describe(two_docks);
        std::vector<NozzleInfo> list = MultiNozzleUtils::build_nozzle_list(t);
        CHECK(MultiNozzleUtils::rack_hotend_capacities(t, list) == std::vector<int>{3, 1});
        // Four filaments fit, so no virtual hotend is added.
        CHECK(MultiNozzleUtils::add_virtual_rack_hotends(t, list, {0, 1, 2, 3}, unsized, "0.4") == std::vector<int>{3, 1});
        CHECK(list.size() == 2);
    }

    SECTION("the printer reports four lanes on the first hotend")
    {
        ReportedCapabilities reported;
        reported.material_units.push_back({4, {0}, {}, {0, 0, 0, 0}});
        const MachineTopology   t    = describe(two_docks, false, &reported);
        std::vector<NozzleInfo> list = MultiNozzleUtils::build_nozzle_list(t);
        CHECK(MultiNozzleUtils::rack_hotend_capacities(t, list) == std::vector<int>{4, 1});
        CHECK(MultiNozzleUtils::add_virtual_rack_hotends(t, list, {0, 1, 2, 3}, unsized, "0.4") == std::vector<int>{4, 1});
        CHECK(list.size() == 2);
    }

    SECTION("with no lane, every hotend holds one filament and the rest go to virtual hotends")
    {
        const MachineTopology   t    = describe(two_docks);
        std::vector<NozzleInfo> list = MultiNozzleUtils::build_nozzle_list(t);
        CHECK(MultiNozzleUtils::rack_hotend_capacities(t, list) == std::vector<int>{1, 1});
        CHECK(MultiNozzleUtils::add_virtual_rack_hotends(t, list, {0, 1, 2, 3}, unsized, "0.4") == std::vector<int>{1, 1, 1, 1});
        REQUIRE(list.size() == 4);
        CHECK(list[2].group_id == 2);
        CHECK(list[3].diameter == "0.4");
    }

    SECTION("a 4-slot AMS on the first hotend and a lane per dock give it five places")
    {
        DynamicPrintConfig h3c = h3c_config();
        h3c.set_deserialize_strict("extruder_ams_count", "4#1");
        const MachineTopology   t    = describe(h3c);
        std::vector<NozzleInfo> list = MultiNozzleUtils::build_nozzle_list(t);
        std::vector<int>        expected(9, 1);
        expected[0] = 5;
        CHECK(MultiNozzleUtils::rack_hotend_capacities(t, list) == expected);
    }
}
