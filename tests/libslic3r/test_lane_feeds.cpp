#include <catch2/catch_all.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <cstddef>
#include <map>
#include <string>
#include <vector>

using namespace Slic3r;

namespace {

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

TEST_CASE("parse_lane_feeds reads one 1-based toolhead per lane", "[lane_feeds]")
{
    CHECK(parse_lane_feeds("1,1,2,3,4", 4) == std::vector<int>({ 1, 1, 2, 3, 4 }));
    CHECK(parse_lane_feeds(" 1 , 1,2 ,3, 4 ", 4) == std::vector<int>({ 1, 1, 2, 3, 4 }));
    CHECK(parse_lane_feeds("2", 2) == std::vector<int>({ 2 }));
}

TEST_CASE("parse_lane_feeds rejects text that is not a list of the printer's toolheads", "[lane_feeds]")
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

TEST_CASE("configured_lane_feeds applies to multi-toolhead printers only", "[lane_feeds]")
{
    CHECK(configured_lane_feeds(printer_config(4, "1,1,2,3,4")) == std::vector<int>({ 1, 1, 2, 3, 4 }));
    // One nozzle, or one nozzle shared by every filament: there is no toolhead to choose.
    CHECK(configured_lane_feeds(printer_config(1, "1,1")).empty());
    CHECK(configured_lane_feeds(printer_config(4, "1,1,2,3,4", true)).empty());
    CHECK(configured_lane_feeds(printer_config(4, "")).empty());
    CHECK(configured_lane_feeds(printer_config(4, "1,1,2,9,4")).empty());
}

TEST_CASE("apply_lane_feeds writes the filament map and selects the manual mode", "[lane_feeds]")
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
        config.set_key_value("filament_map_mode", new ConfigOptionEnum<FilamentMapMode>(fmmAutoForFlush));
        std::vector<int> filament_map{ 4, 4, 4, 4, 1, 3 };

        REQUIRE(apply_lane_feeds(config, filament_map));
        CHECK(filament_map == std::vector<int>({ 1, 1, 2, 3, 4, 3 }));
        CHECK(filament_map_mode(config) == int(fmmManual));
        // Fewer filaments than lanes take the first lanes.
        std::vector<int> short_map{ 4, 4 };
        REQUIRE(apply_lane_feeds(config, short_map));
        CHECK(short_map == std::vector<int>({ 1, 1 }));

        std::vector<int> unwired_map{ 4, 3 };
        config = printer_config(4, "");
        config.set_key_value("filament_map_mode", new ConfigOptionEnum<FilamentMapMode>(fmmAutoForFlush));
        REQUIRE_FALSE(apply_lane_feeds(config, unwired_map));
        CHECK(unwired_map == std::vector<int>({ 4, 3 }));
        CHECK(filament_map_mode(config) == int(fmmAutoForFlush));
    }
}

TEST_CASE("filaments_sharing_a_toolhead lists the filaments of each toolhead that has several", "[lane_feeds]")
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
