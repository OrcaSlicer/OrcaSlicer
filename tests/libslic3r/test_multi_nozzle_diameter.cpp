#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <vector>
#include <cstddef>
#include <string>

#include "libslic3r/Config.hpp"
#include "libslic3r/LocalesUtils.hpp"
#include "libslic3r/PrintConfig.hpp"

using namespace Slic3r;

// H3C-shaped printer: one extruder with a 9-slot hotend rack.
static PrintConfig h3c_config()
{
    PrintConfig config;
    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    config.set_deserialize_strict("handle_hotend_as_extruder", "1");
    return config;
}

TEST_CASE("nozzle_diameter_for_filament uses the filament's chosen diameter", "[MultiNozzle]")
{
    PrintConfig config = h3c_config();
    // Strings serialize with ";" between entries, so set the entries directly.
    config.filament_diameter_map.values = {"0.8", "", "0.4;0.6"};
    REQUIRE(nozzle_diameter_for_filament(config, 1, true) == 0.8);
    // Not chosen, or several candidates: the extruder's nozzle.
    REQUIRE(nozzle_diameter_for_filament(config, 2, true) == 0.4);
    REQUIRE(nozzle_diameter_for_filament(config, 3, true) == 0.4);
}

TEST_CASE("multi_nozzle_diameter_mode and the rack check read the config", "[MultiNozzle]")
{
    DynamicPrintConfig config;
    REQUIRE_FALSE(multi_nozzle_diameter_mode_enabled(config));
    config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
    REQUIRE(multi_nozzle_diameter_mode_enabled(config));

    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    REQUIRE_FALSE(is_single_ext_multi_nozzle(config));
    config.set_deserialize_strict("handle_hotend_as_extruder", "1");
    REQUIRE(is_single_ext_multi_nozzle(config));
    config.set_deserialize_strict("nozzle_diameter", "0.4,0.4");
    REQUIRE_FALSE(is_single_ext_multi_nozzle(config));
}

TEST_CASE("Layer grid anchors to 0.2 only in multi nozzle diameter mode", "[MultiNozzle]")
{
    DynamicPrintConfig config;
    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("printer_variant", "0.4");
    CHECK(primary_nozzle_diameter(config) == Catch::Approx(0.4));
    CHECK(layer_grid_nozzle_diameter(config) == Catch::Approx(0.4));
    CHECK(layer_grid_subdivision(config) == 1);

    config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
    CHECK(layer_grid_nozzle_diameter(config) == Catch::Approx(0.2));
    CHECK(layer_grid_subdivision(config) == 2);

    config.set_deserialize_strict("printer_variant", "0.8");
    CHECK(layer_grid_subdivision(config) == 4);
}

TEST_CASE("A rack built from filament sizes gives each extra size its own hotend", "[MultiNozzle]")
{
    DynamicPrintConfig config;
    config.set_deserialize_strict("printer_variant", "0.4");
    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    config.set_deserialize_strict("default_nozzle_volume_type",
                                  "Standard,Standard,Standard,Standard,Standard,Standard,Standard,TPU285,Standard");

    // Two 0.4 filaments share the AMS hotend; two 0.8 filaments need a hotend each.
    MultiNozzleRackSlots rack = build_multi_nozzle_rack_for_filaments(config, {0.4, 0.8, 0.4, 0.8});
    REQUIRE(rack.counts == std::vector<int>{9});
    REQUIRE(rack.volume_types.size() == 9);
    REQUIRE(rack.diameters.size() == 9);
    CHECK(rack.diameters[0] == Catch::Approx(0.4));
    CHECK(rack.diameters[1] == Catch::Approx(0.8));
    CHECK(rack.diameters[2] == Catch::Approx(0.8));
    CHECK(rack.diameters[3] == Catch::Approx(0.4));
    CHECK(rack.volume_types[7] == int(nvtTPU285));

    // The most used size takes the AMS hotend; the TPU285 slot is skipped.
    rack = build_multi_nozzle_rack_for_filaments(config, {0.6, 0.6, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2, 0.2});
    CHECK(rack.diameters[0] == Catch::Approx(0.2));
    for (size_t slot = 1; slot <= 2; ++slot)
        CHECK(rack.diameters[slot] == Catch::Approx(0.6));
    CHECK(rack.diameters[7] == Catch::Approx(0.2));

    // No rack, no slots.
    DynamicPrintConfig single;
    single.set_deserialize_strict("nozzle_diameter", "0.4");
    CHECK(build_multi_nozzle_rack_for_filaments(single, {0.4, 0.8}).counts.empty());
}


TEST_CASE("normalize_fdm_1 keeps only the chosen nozzle sizes the printer has", "[MultiNozzle]")
{
    // A 3MF saved with chosen sizes, sliced the way the CLI does: Print::apply() runs normalize_fdm_1().
    DynamicPrintConfig config;
    config.set_deserialize_strict("nozzle_diameter", "0.4");
    config.set_deserialize_strict("extruder_max_nozzle_count", "9");
    config.set_deserialize_strict("handle_hotend_as_extruder", "1");
    const std::vector<std::string> chosen  = {"0.8", "", "0.4"};
    const std::vector<std::string> cleared = {"", "", ""};
    const std::vector<std::string> only_04 = {"", "", "0.4"};
    config.set_key_value("filament_diameter_map", new ConfigOptionStrings(chosen));
    auto map = [&config]() { return config.option<ConfigOptionStrings>("filament_diameter_map")->values; };

    SECTION("Mode off: a 0.8 filament slices with the printer's 0.4 nozzle") {
        config.normalize_fdm_1();
        CHECK(map() == cleared);
    }
    SECTION("Mode on, every rack slot 0.4: the 0.8 pick is cleared and the 0.4 pick stays") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.4,0.4");
        config.normalize_fdm_1();
        CHECK(map() == only_04);
    }
    SECTION("Mode on, without a rack list, on a printer with one nozzle size") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.normalize_fdm_1();
        CHECK(map() == only_04);
    }
    SECTION("Mode on, a rack built of only 0.8 hotends: a lone 0.8 filament keeps its size") {
        // #18404's update_multi_nozzle_rack() builds this rack when every filament asks for 0.8 on a 0.4 printer.
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.8,0.8");
        config.set_key_value("filament_diameter_map", new ConfigOptionStrings({"0.8"}));
        config.normalize_fdm_1();
        CHECK(map() == std::vector<std::string>{"0.8"});
        PrintConfig print_config;
        print_config.apply(config, true);
        CHECK(nozzle_diameter_for_filament(print_config, 1, true) == Catch::Approx(0.8));
    }
    SECTION("Mode on, a rack of only 0.8 hotends: a 0.4 pick is cleared") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.8,0.8");
        config.normalize_fdm_1();
        CHECK(map() == std::vector<std::string>{"0.8", "", ""});
    }
    SECTION("Mode on with a rack of mixed sizes: the chosen sizes stay") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.8,0.4");
        config.normalize_fdm_1();
        CHECK(map() == chosen);
    }
    SECTION("Mode on with a rack of mixed sizes: a size the rack lacks is cleared") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("extruder_nozzle_diameter", "0.4,0.6,0.4");
        config.set_key_value("filament_diameter_map", new ConfigOptionStrings({"0.8", "0.6", "0.4;0.6", "0.4;0.8"}));
        config.normalize_fdm_1();
        CHECK(map() == std::vector<std::string>{"", "0.6", "0.4;0.6", ""});
    }
    SECTION("Mode on, two extruders of different sizes and no rack list: the chosen sizes stay") {
        config.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
        config.set_deserialize_strict("handle_hotend_as_extruder", "0");
        config.set_deserialize_strict("nozzle_diameter", "0.4,0.8");
        config.normalize_fdm_1();
        CHECK(map() == chosen);
    }
}

TEST_CASE("sync_mixed_filament_nozzle_diameters gives a mixed slot the size its components share", "[MultiNozzle]")
{
    // Filaments 1 and 2 are physical; slot 3 mixes them.
    DynamicPrintConfig config;
    config.set_key_value("filament_is_mixed", new ConfigOptionBools({false, false, true}));
    config.set_key_value("filament_mixed_components", new ConfigOptionStrings({"", "", "1,2"}));
    auto map = [&config]() { return config.option<ConfigOptionStrings>("filament_diameter_map")->values; };

    SECTION("Components that share a size give it to the mixed slot") {
        config.set_key_value("filament_diameter_map", new ConfigOptionStrings({"0.6", "0.6", ""}));
        sync_mixed_filament_nozzle_diameters(config);
        const std::vector<std::string> values = map();
        REQUIRE(values.size() == 3);
        CHECK(values[0] == "0.6");
        CHECK(values[1] == "0.6");
        CHECK(string_to_double_decimal_point(values[2]) == Catch::Approx(0.6));
    }
    SECTION("Components of different sizes leave the mixed slot unsized, clearing an old size") {
        config.set_key_value("filament_diameter_map", new ConfigOptionStrings({"0.6", "0.4", "0.6"}));
        sync_mixed_filament_nozzle_diameters(config);
        CHECK(map() == std::vector<std::string>{"0.6", "0.4", ""});
    }
    SECTION("An unsized component leaves the mixed slot unsized") {
        config.set_key_value("filament_diameter_map", new ConfigOptionStrings({"0.6", "", "0.6"}));
        sync_mixed_filament_nozzle_diameters(config);
        CHECK(map() == std::vector<std::string>{"0.6", "", ""});
    }
}
