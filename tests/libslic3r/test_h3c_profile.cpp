#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <vector>
#include "libslic3r/Config.hpp"
#include "libslic3r/PlaceholderParser.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/PrintConfig.hpp"

using namespace Slic3r;

TEST_CASE("H3C fin extrusion temperatures survive config loading and reach custom G-code", "[Config][H3C]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    REQUIRE(config.option<ConfigOptionInts>("fins_extrude_safe_temp")->values == std::vector<int>{0});
    config.set_deserialize_strict("fins_extrude_safe_temp", "57,100");
    PlaceholderParser parser;
    parser.apply_config(config);
    CHECK(parser.process("{fins_extrude_safe_temp[0]}") == "57");
    CHECK(parser.process("{fins_extrude_safe_temp[1]}") == "100");
}

TEST_CASE("TPU285 retains its dedicated nozzle identity in presets and rack statistics", "[Config][H3C]")
{
    CHECK(int(nvtTPU285) == 4);
    CHECK(convert_to_nvt_type("Direct Drive TPU285") == nvtTPU285);
    CHECK(get_extruder_variant_string(etDirectDrive, nvtTPU285) == "Direct Drive TPU285");
    DynamicPrintConfig config;
    config.set_deserialize_strict("nozzle_volume_type", "TPU285");
    CHECK(config.opt_serialize("nozzle_volume_type") == "TPU285");
    const auto stats = get_extruder_nozzle_stats({"Standard#7|High Flow#1|TPU285#1"});
    REQUIRE(stats.size() == 1);
    CHECK(stats.front().at(nvtTPU285) == 1);
    CHECK(save_extruder_nozzle_stats_to_string(stats).front() == "Standard#7|High Flow#1|TPU285#1");
}

TEST_CASE("H3C preset switches keep the rack counts and layer height slots in sync", "[Preset][H3C]")
{
    PresetBundle library, bundle;
    library.load_vendor_configs_from_json(PROFILES_DIR, "OrcaFilamentLibrary", PresetBundle::LoadSystem,
                                          ForwardCompatibilitySubstitutionRule::Disable, nullptr, false);
    bundle.load_vendor_configs_from_json(PROFILES_DIR, "BBL", PresetBundle::LoadSystem,
                                         ForwardCompatibilitySubstitutionRule::Disable, &library, false);
    REQUIRE(bundle.error_count() == 0);

    // The 0.2 mm preset overrides the mixed rack it inherits from the 0.4 mm printer.
    for (const std::string diameter : {"0.4", "0.2", "0.6", "0.8"}) {
        CAPTURE(diameter);
        REQUIRE(bundle.printers.select_preset_by_name("Bambu Lab H3C " + diameter + " nozzle", false));
        bundle.reset_default_nozzle_volume_type();
        const auto &config = bundle.printers.get_edited_preset().config;
        const bool mixed = diameter != "0.2";
        std::vector<NozzleVolumeType> slots(9, nvtStandard);
        if (mixed)
            slots[7] = nvtTPU285;
        CHECK(bundle.layer_height_tool_count() == 9);
        CHECK(get_default_nozzle_volume_slots(config, 0) == slots);
        CHECK(config.opt_serialize("extruder_nozzle_stats") == (mixed ? "Standard#8|TPU285#1" : "Standard#9"));
        CHECK(bundle.project_config.opt_serialize("nozzle_volume_type") == (mixed ? "Hybrid" : "Standard"));
    }
}
