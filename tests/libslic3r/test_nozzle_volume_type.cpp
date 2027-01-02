#include <catch2/catch_all.hpp>
#include <algorithm>
#include <set>
#include <string>
#include "catch2/generators/catch_generators.hpp"
#include "catch2/catch_message.hpp"
#include "libslic3r/Config.hpp"
#include <vector>
#include <algorithm>

#include <catch2/catch_test_macros.hpp>
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Preset.hpp"

using namespace Slic3r;

TEST_CASE("convert_to_nvt_type maps extruder variant strings to nozzle volume types", "[Config]")
{
    SECTION("Direct Drive variants") {
        REQUIRE(convert_to_nvt_type("Direct Drive Standard") == nvtStandard);
        REQUIRE(convert_to_nvt_type("Direct Drive High Flow") == nvtHighFlow);
        REQUIRE(convert_to_nvt_type("Direct Drive TPU High Flow") == nvtTPUHighFlow);
        REQUIRE(convert_to_nvt_type("Direct Drive E3D High Flow") == nvtE3DHighFlow);
        REQUIRE(convert_to_nvt_type("Direct Drive Extra High Flow") == nvtExtraHighFlow);
    }

    SECTION("Bowden variants") {
        REQUIRE(convert_to_nvt_type("Bowden Standard") == nvtStandard);
        REQUIRE(convert_to_nvt_type("Bowden High Flow") == nvtHighFlow);
        REQUIRE(convert_to_nvt_type("Bowden E3D High Flow") == nvtE3DHighFlow);
        REQUIRE(convert_to_nvt_type("Bowden Extra High Flow") == nvtExtraHighFlow);
    }

    SECTION("Unparsable strings fall back to hybrid") {
        REQUIRE(convert_to_nvt_type("Unknown Extruder") == nvtHybrid);
        REQUIRE(convert_to_nvt_type("") == nvtHybrid);
        REQUIRE(convert_to_nvt_type("High Flow") == nvtHybrid);
        REQUIRE(convert_to_nvt_type("Direct Drive") == nvtHybrid);
    }

    SECTION("Whitespace around the volume-type remainder is trimmed") {
        REQUIRE(convert_to_nvt_type("Direct Drive  High Flow ") == nvtHighFlow);
        REQUIRE(convert_to_nvt_type(" Bowden Standard") == nvtStandard);
    }
}

TEST_CASE("E3D High Flow is nozzle volume type 5, after TPU285 at 4", "[Config]")
{
    REQUIRE(int(nvtE3DHighFlow) == 5);
    REQUIRE(get_valid_nozzle_volume_type() == std::set<NozzleVolumeType>{nvtStandard, nvtHighFlow, nvtTPUHighFlow, nvtTPU285, nvtE3DHighFlow, nvtExtraHighFlow});
    REQUIRE(get_nozzle_volume_type_string(nvtE3DHighFlow) == "E3D High Flow");
    REQUIRE(get_extruder_variant_string(etDirectDrive, nvtE3DHighFlow) == "Direct Drive E3D High Flow");
    REQUIRE(get_extruder_variant_string(etBowden, nvtE3DHighFlow) == "Bowden E3D High Flow");

    SECTION("nozzle_volume_type round-trips it by name") {
        DynamicPrintConfig config;
        config.set_deserialize_strict("nozzle_volume_type", "Standard,E3D High Flow");
        REQUIRE(config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values == std::vector<int>{nvtStandard, nvtE3DHighFlow});
        REQUIRE(config.opt_serialize("nozzle_volume_type") == "Standard,E3D High Flow");
    }

    SECTION("its variant is found by value, not mistaken for High Flow") {
        const std::vector<std::string> variant_list = {"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive E3D High Flow"};
        const std::vector<int>         variant_ids  = {1, 1, 1};
        REQUIRE(get_config_index_base(nvtE3DHighFlow, etDirectDrive, 1, variant_list, variant_ids) == 2);
        REQUIRE(get_config_index_base(nvtHighFlow, etDirectDrive, 1, variant_list, variant_ids) == 1);
    }
}

TEST_CASE("TPU285 round trips as nozzle volume type 4 and its dedicated variant", "[Config][TPU285]")
{
    CHECK(int(nvtTPU285) == 4);
    CHECK(get_nozzle_volume_type_string(nvtTPU285) == "TPU285");
    CHECK(get_extruder_variant_string(etDirectDrive, nvtTPU285) == "Direct Drive TPU285");
    CHECK(convert_to_nvt_type("Direct Drive TPU285") == nvtTPU285);
    CHECK(get_config_index_base(nvtTPU285, etDirectDrive, 1,
        {"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive TPU285"}, {1, 1, 1}) == 2);
    const auto key = GENERATE("nozzle_volume_type", "default_nozzle_volume_type", "extruder_nozzle_volume_type");
    DynamicPrintConfig config;
    config.set_deserialize_strict(key, "TPU285");
    CHECK(config.option<ConfigOptionEnumsGeneric>(key)->values == std::vector<int>{4});
    CHECK(config.opt_serialize(key) == "TPU285");
    const auto stats = get_extruder_nozzle_stats({"Standard#1|TPU285#2"});
    REQUIRE(stats.size() == 1);
    CHECK(stats[0].at(nvtTPU285) == 2);
    CHECK(save_extruder_nozzle_stats_to_string(stats) == std::vector<std::string>{"Standard#1|TPU285#2"});
    CHECK(legacy_fallback_nozzle_volume_type(nvtTPU285) == nvtStandard);
}

TEST_CASE("Nozzle printability respects complete variants and the dedicated TPU285 path", "[Config][TPU285]")
{
    const bool complete = GENERATE(false, true);
    const auto nozzle = GENERATE(nvtStandard, nvtHighFlow, nvtTPUHighFlow, nvtTPU285, nvtE3DHighFlow, nvtExtraHighFlow);
    const std::vector<std::string> variants = GENERATE(
        std::vector<std::string>{},
        std::vector<std::string>{"Direct Drive Standard"},
        std::vector<std::string>{"Direct Drive Standard", "Direct Drive High Flow"},
        std::vector<std::string>{"Direct Drive Standard", "Direct Drive TPU285"},
        std::vector<std::string>{"Direct Drive TPU285"});
    bool expected = false;
    for (const auto &variant : variants)
        if (convert_to_nvt_type(variant) == nozzle) expected = true;
    if (!complete)
        expected = std::any_of(variants.begin(), variants.end(), [](const std::string &variant) {
            return variant == "Direct Drive TPU285";
        }) == (nozzle == nvtTPU285);
    CAPTURE(complete, nozzle, variants);
    CHECK(is_nozzle_printable_for_filament(nozzle, variants, complete) == expected);
}

TEST_CASE("P3C preset compatibility filters the dedicated TPU285 path", "[Config][Preset][TPU285]")
{
    const auto nozzle = GENERATE(nvtStandard, nvtHighFlow, nvtTPU285);
    const bool uses_285 = GENERATE(false, true);
    Preset printer(Preset::TYPE_PRINTER, "P3C test");
    printer.config = DynamicPrintConfig::full_print_config();
    printer.config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {
        "Direct Drive Standard,Direct Drive High Flow,Direct Drive TPU285"};
    printer.config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values = {nozzle};
    Preset filament(Preset::TYPE_FILAMENT, "TPU test");
    filament.config = DynamicPrintConfig::full_print_config();
    filament.config.option<ConfigOptionStrings>("filament_extruder_variant")->values = {
        uses_285 ? "Direct Drive TPU285" : "Direct Drive Standard"};
    CHECK(is_compatible_with_printer(PresetWithVendorProfile(filament, nullptr), PresetWithVendorProfile(printer, nullptr)) ==
          (uses_285 == (nozzle == nvtTPU285)));
}

TEST_CASE("Extra High Flow is nozzle volume type 6, after E3D High Flow", "[Config]")
{
    REQUIRE(int(nvtExtraHighFlow) == 6);
    REQUIRE(get_nozzle_volume_type_string(nvtExtraHighFlow) == "Extra High Flow");
    REQUIRE(get_extruder_variant_string(etDirectDrive, nvtExtraHighFlow) == "Direct Drive Extra High Flow");
    REQUIRE(get_extruder_variant_string(etBowden, nvtExtraHighFlow) == "Bowden Extra High Flow");

    SECTION("nozzle_volume_type round-trips it by name") {
        DynamicPrintConfig config;
        config.set_deserialize_strict("nozzle_volume_type", "Standard,Extra High Flow");
        REQUIRE(config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values == std::vector<int>{nvtStandard, nvtExtraHighFlow});
        REQUIRE(config.opt_serialize("nozzle_volume_type") == "Standard,Extra High Flow");
    }

    SECTION("its variant is found by value, not mistaken for High Flow") {
        const std::vector<std::string> variant_list = {"Direct Drive Standard", "Direct Drive High Flow", "Direct Drive Extra High Flow"};
        const std::vector<int>         variant_ids  = {1, 1, 1};
        REQUIRE(get_config_index_base(nvtExtraHighFlow, etDirectDrive, 1, variant_list, variant_ids) == 2);
        REQUIRE(get_config_index_base(nvtHighFlow, etDirectDrive, 1, variant_list, variant_ids) == 1);
    }
}

TEST_CASE("get_extruder_supported_nozzle_volume_types reads the extruder's variant list", "[Config]")
{
    DynamicPrintConfig config;
    // H2C: the left extruder offers E3D High Flow, the right (nozzle rack) extruder does not.
    config.set_deserialize_strict("extruder_type", "Direct Drive,Direct Drive");
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {
        "Direct Drive Standard,Direct Drive High Flow,Direct Drive E3D High Flow",
        "Direct Drive Standard,Direct Drive High Flow"};

    REQUIRE(get_extruder_supported_nozzle_volume_types(config, 0) == std::set<NozzleVolumeType>{nvtStandard, nvtHighFlow, nvtE3DHighFlow});
    REQUIRE(get_extruder_supported_nozzle_volume_types(config, 1) == std::set<NozzleVolumeType>{nvtStandard, nvtHighFlow});

    SECTION("an E3D-only list does not report plain High Flow") {
        config.option<ConfigOptionStrings>("extruder_variant_list")->values[1] = "Direct Drive Standard,Direct Drive E3D High Flow";
        REQUIRE(get_extruder_supported_nozzle_volume_types(config, 1) == std::set<NozzleVolumeType>{nvtStandard, nvtE3DHighFlow});
    }

    SECTION("an Extra High Flow list does not report plain High Flow") {
        config.option<ConfigOptionStrings>("extruder_variant_list")->values[1] = "Direct Drive Standard,Direct Drive Extra High Flow";
        REQUIRE(get_extruder_supported_nozzle_volume_types(config, 1) == std::set<NozzleVolumeType>{nvtStandard, nvtExtraHighFlow});
    }

    SECTION("an extruder past the profile's lists gives the empty, unknown set") {
        REQUIRE(get_extruder_supported_nozzle_volume_types(config, 2).empty());
        REQUIRE(get_extruder_supported_nozzle_volume_types(config, -1).empty());
    }
}

TEST_CASE("A hotend rack counts as a multi nozzle extruder for the sliced file", "[Config]")
{
    DynamicPrintConfig rack;
    rack.set_deserialize_strict("extruder_max_nozzle_count", "9");
    CHECK(has_multi_nozzle_extruder(rack));

    DynamicPrintConfig two_extruders;
    two_extruders.set_deserialize_strict("extruder_max_nozzle_count", "1,6");
    CHECK(has_multi_nozzle_extruder(two_extruders));

    DynamicPrintConfig single;
    single.set_deserialize_strict("extruder_max_nozzle_count", "1");
    CHECK_FALSE(has_multi_nozzle_extruder(single));

    DynamicPrintConfig unset_entry;
    unset_entry.set_deserialize_strict("extruder_max_nozzle_count", "nil");
    CHECK_FALSE(has_multi_nozzle_extruder(unset_entry));

    CHECK_FALSE(has_multi_nozzle_extruder(DynamicPrintConfig()));
}

TEST_CASE("TPU285 is nozzle volume type 4, BambuStudio's value for the H3C's 2.85mm TPU hotend", "[Config]")
{
    REQUIRE(int(nvtTPU285) == 4);
    REQUIRE(get_nozzle_volume_type_string(nvtTPU285) == "TPU285");
    REQUIRE(convert_to_nvt_type("Direct Drive TPU285") == nvtTPU285);
    REQUIRE(get_extruder_variant_string(etDirectDrive, nvtTPU285) == "Direct Drive TPU285");

    SECTION("nozzle_volume_type round-trips it by name") {
        DynamicPrintConfig config;
        config.set_deserialize_strict("nozzle_volume_type", "Standard,TPU285");
        REQUIRE(config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values == std::vector<int>{nvtStandard, nvtTPU285});
        REQUIRE(config.opt_serialize("nozzle_volume_type") == "Standard,TPU285");
    }
}

TEST_CASE("default_nozzle_volume_type is read per extruder or per rack slot", "[Config]")
{
    DynamicPrintConfig config;

    SECTION("one value per rack slot (H3C: 9 slots, slot 8 is TPU285)") {
        config.set_deserialize_strict("nozzle_diameter", "0.4");
        config.set_deserialize_strict("extruder_max_nozzle_count", "9");
        config.set_deserialize_strict("default_nozzle_volume_type",
                                      "Standard,Standard,Standard,Standard,Standard,Standard,Standard,TPU285,Standard");
        const std::vector<NozzleVolumeType> slots = get_default_nozzle_volume_slots(config, 0);
        REQUIRE(slots.size() == 9);
        REQUIRE(std::count(slots.begin(), slots.end(), nvtStandard) == 8);
        REQUIRE(slots[7] == nvtTPU285);
        REQUIRE(get_extruder_default_nozzle_volume_type(config, 0) == nvtHybrid);
        REQUIRE(get_default_nozzle_volume_types_per_extruder(config) == std::vector<int>{nvtHybrid});
    }

    SECTION("one value per extruder keeps that value for every slot") {
        config.set_deserialize_strict("nozzle_diameter", "0.4,0.4");
        config.set_deserialize_strict("extruder_max_nozzle_count", "1,6");
        config.set_deserialize_strict("default_nozzle_volume_type", "Standard,High Flow");
        REQUIRE(get_default_nozzle_volume_slots(config, 0) == std::vector<NozzleVolumeType>{nvtStandard});
        REQUIRE(get_default_nozzle_volume_slots(config, 1) == std::vector<NozzleVolumeType>(6, nvtHighFlow));
        REQUIRE(get_default_nozzle_volume_types_per_extruder(config) == std::vector<int>{nvtStandard, nvtHighFlow});
    }

    SECTION("a list of the wrong length falls back to Standard") {
        config.set_deserialize_strict("nozzle_diameter", "0.4");
        config.set_deserialize_strict("extruder_max_nozzle_count", "9");
        config.set_deserialize_strict("default_nozzle_volume_type", "Standard,TPU285,Standard");
        REQUIRE(get_default_nozzle_volume_slots(config, 0) == std::vector<NozzleVolumeType>(9, nvtStandard));
    }
}
