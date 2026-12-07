#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "test_helpers.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/NozzleInventory.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"

#include <string>
#include <vector>

using namespace Slic3r;

TEST_CASE("P3C multi diameter printing rejects unavailable nozzles and guards unported slicing", "[MultiDiameter]")
{
    PresetBundle library, bundle;
    library.load_vendor_configs_from_json(PROFILES_DIR, "OrcaFilamentLibrary", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, nullptr, false);
    bundle.load_vendor_configs_from_json(PROFILES_DIR, "BBL", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, &library, false);
    REQUIRE(bundle.error_count() == 0);
    for (Preset &printer : bundle.printers) printer.is_visible = true;
    for (Preset &process : bundle.prints) process.is_visible = true;
    REQUIRE(bundle.printers.select_preset_by_name("Bambu Lab P3C 0.4 nozzle", false));
    bundle.nozzle_inventory.select_printer(bundle.printers);
    bundle.nozzle_inventory.user_set_slots(0, {{"0.4", nvtStandard, NozzleSlotStatus::Normal},
        {"0.6", nvtStandard, NozzleSlotStatus::Normal}, {"0.6", nvtTPU285, NozzleSlotStatus::Normal}});
    Preset printer = bundle.printers.get_edited_preset();
    const Preset *process = bundle.prints.find_preset("0.20mm Standard @BBL P3C", false);
    const Preset *filament = bundle.filaments.find_preset("Bambu PLA Basic @BBL P3C", false);
    REQUIRE(process);
    REQUIRE(filament);
    DynamicPrintConfig project = bundle.project_config;
    project.set_deserialize_strict("multi_nozzle_diameter_mode", "1");
    project.option<ConfigOptionStrings>("filament_diameter_map", true)->values = {"0.4", "0.6"};
    Preset process_copy = *process;
    std::vector<Preset> filaments{*filament, *filament};
    DynamicPrintConfig config = PresetBundle::construct_full_config(printer, process_copy, project,
        filaments, true, std::vector<int>{1, 1}, std::vector<int>{nvtStandard, nvtStandard});
    const auto selection = GENERATE(std::string("0.6"), std::string("0.8"), std::string("0.6junk"));
    config.option<ConfigOptionStrings>("filament_diameter_map")->values[1] = selection;
    Print print;
    print.is_BBL_printer() = true;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", "1"}}, {{"extruder", "2"}}};
    Test::init_print({Test::cube(10.), Test::cube(10.)}, print, model, config, &overrides);
    const auto error = print.validate();
    CAPTURE(error.string);
    if (selection == "0.6") {
        CHECK(validate_multi_nozzle_selections(config, {0, 1}).empty());
        CHECK_THAT(error.string, Catch::Matchers::ContainsSubstring("Multi-diameter slicing is not available yet"));
    } else if (selection == "0.8")
        CHECK_THAT(error.string, Catch::Matchers::ContainsSubstring("not installed"));
    else
        CHECK_THAT(error.string, Catch::Matchers::ContainsSubstring("Select an installed nozzle"));
    // Guard callers that bypass validation, including reuse of already sliced state.
    CHECK_THROWS_AS(print.process(), SlicingError);
    CHECK_THROWS_AS(print.export_gcode("unused.gcode", nullptr), SlicingError);
}

TEST_CASE("Multi diameter validation restricts 2.85 mm filament to TPU285", "[MultiDiameter][TPU285]")
{
    DynamicPrintConfig config;
    config.set_deserialize_strict({{"multi_nozzle_diameter_mode", "1"}, {"printer_model", "Bambu Lab P3C"},
        {"nozzle_diameter", "0.4"}, {"handle_hotend_as_extruder", "1"}, {"extruder_max_nozzle_count", "7"},
        {"filament_diameter_map", "0.6"}, {"extruder_nozzle_diameter", "0.6,0.6"},
        {"extruder_nozzle_volume_type", "Standard,TPU285"}, {"filament_diameter", "2.85"}});
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {nvtStandard};
    CHECK_THAT(validate_multi_nozzle_selections(config, {0}), Catch::Matchers::ContainsSubstring("filament diameter"));
    config.option<ConfigOptionInts>("filament_volume_map")->values = {nvtTPU285};
    CHECK(validate_multi_nozzle_selections(config, {0}).empty());
    config.set_deserialize_strict("multi_nozzle_diameter_mode", "0");
    config.option<ConfigOptionStrings>("filament_diameter_map")->values = {"invalid"};
    CHECK(validate_multi_nozzle_selections(config, {0}).empty());
}
