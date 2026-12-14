#include <catch2/catch_all.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <cstddef>
#include <string>
#include <vector>

using namespace Slic3r;

namespace {

// A full config for a printer with `toolheads` nozzles and the given map text.
DynamicPrintConfig printer_config(size_t toolheads, const std::string &filament_toolhead_map, bool single_extruder_multi_material = false)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("nozzle_diameter", new ConfigOptionFloats(toolheads, 0.4));
    config.set_key_value("single_extruder_multi_material", new ConfigOptionBool(single_extruder_multi_material));
    config.set_key_value("filament_toolhead_map", new ConfigOptionString(filament_toolhead_map));
    return config;
}

int filament_map_mode(const DynamicPrintConfig &config)
{
    return config.option("filament_map_mode")->getInt();
}

} // namespace

TEST_CASE("parse_filament_toolhead_map reads one 1-based toolhead per filament slot", "[filament_toolhead_map]")
{
    CHECK(parse_filament_toolhead_map("1,1,2,3,4", 4) == std::vector<int>({ 1, 1, 2, 3, 4 }));
    CHECK(parse_filament_toolhead_map(" 1 , 1,2 ,3, 4 ", 4) == std::vector<int>({ 1, 1, 2, 3, 4 }));
    CHECK(parse_filament_toolhead_map("2", 2) == std::vector<int>({ 2 }));
}

TEST_CASE("parse_filament_toolhead_map rejects text that is not a list of the printer's toolheads", "[filament_toolhead_map]")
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
    CHECK(parse_filament_toolhead_map(text, 4).empty());
}

TEST_CASE("active_filament_toolhead_map applies to multi-toolhead printers only", "[filament_toolhead_map]")
{
    CHECK(active_filament_toolhead_map(printer_config(4, "1,1,2,3,4")) == std::vector<int>({ 1, 1, 2, 3, 4 }));
    // One nozzle, or one nozzle shared by every filament: there is no toolhead to choose.
    CHECK(active_filament_toolhead_map(printer_config(1, "1,1")).empty());
    CHECK(active_filament_toolhead_map(printer_config(4, "1,1,2,3,4", true)).empty());
    CHECK(active_filament_toolhead_map(printer_config(4, "")).empty());
    CHECK(active_filament_toolhead_map(printer_config(4, "1,1,2,9,4")).empty());
}

TEST_CASE("apply_filament_toolhead_map writes the filament map and selects the manual mode", "[filament_toolhead_map]")
{
    SECTION("slots past the end of the list keep their toolhead") {
        DynamicPrintConfig config = printer_config(4, "1,1,2,3,4");
        config.set_key_value("filament_diameter", new ConfigOptionFloats(6, 1.75));
        config.set_key_value("filament_map", new ConfigOptionInts{ 4, 4, 4, 4, 1, 3 });
        config.set_key_value("filament_map_mode", new ConfigOptionEnum<FilamentMapMode>(fmmAutoForFlush));

        REQUIRE(apply_filament_toolhead_map(config));
        CHECK(config.option<ConfigOptionInts>("filament_map")->values == std::vector<int>({ 1, 1, 2, 3, 4, 3 }));
        CHECK(filament_map_mode(config) == int(fmmManual));
    }

    SECTION("a printer the map does not apply to is left alone") {
        const bool single_extruder_multi_material = GENERATE(false, true);
        // Blank text on a multi-toolhead printer, or valid text on a single-nozzle setup.
        DynamicPrintConfig config = single_extruder_multi_material ? printer_config(4, "1,1,2,3,4", true) : printer_config(4, "");
        config.set_key_value("filament_map", new ConfigOptionInts{ 4, 3, 2, 1, 1 });
        config.set_key_value("filament_map_mode", new ConfigOptionEnum<FilamentMapMode>(fmmAutoForFlush));

        REQUIRE_FALSE(apply_filament_toolhead_map(config));
        CHECK(config.option<ConfigOptionInts>("filament_map")->values == std::vector<int>({ 4, 3, 2, 1, 1 }));
        CHECK(filament_map_mode(config) == int(fmmAutoForFlush));
    }
}

TEST_CASE("filament_toolhead_map_from_extruder_indices writes the list a printer reports", "[filament_toolhead_map]")
{
    SECTION("a reported list round-trips through the parser") {
        const std::string text = filament_toolhead_map_from_extruder_indices({ 0, 0, 1, 2, 3 }, 4);
        CHECK(text == "1,1,2,3,4");
        CHECK(parse_filament_toolhead_map(text, 4) == std::vector<int>({ 1, 1, 2, 3, 4 }));
    }

    SECTION("no text without a complete list of this printer's extruders") {
        CHECK(filament_toolhead_map_from_extruder_indices({}, 4).empty());
        CHECK(filament_toolhead_map_from_extruder_indices({ 0, -1, 1, 2, 3 }, 4).empty());
        CHECK(filament_toolhead_map_from_extruder_indices({ 0, 0, 1, 2, 4 }, 4).empty());
    }
}
