#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <vector>
#include <cstddef>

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

