#include <catch2/catch_all.hpp>
#include "catch2/catch_test_macros.hpp"
#include "catch2/generators/catch_generators.hpp"
#include "catch2/catch_message.hpp"
#include "catch2/matchers/catch_matchers.hpp"
#include "catch2/matchers/catch_matchers_floating_point.hpp"
#include "test_helpers.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include <cmath>
#include <string>
#include <vector>

using namespace Slic3r;

TEST_CASE("P3C validation rejects filament diameters on the wrong nozzle path", "[TPU285]")
{
    const auto nozzle = GENERATE(nvtStandard, nvtHighFlow, nvtTPU285);
    const double diameter = GENERATE(1.75, 2.85);
    DynamicPrintConfig config = Test::multifilament_config(1, {{"layer_change_gcode", "G92 E0"}});
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {
        "Direct Drive Standard,Direct Drive High Flow,Direct Drive TPU285"};
    config.option<ConfigOptionStrings>("printer_extruder_variant", true)->values = {
        get_extruder_variant_string(etDirectDrive, nozzle)};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type", true)->values = {nozzle};
    config.option<ConfigOptionFloats>("filament_diameter")->values = {diameter};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {nozzle};
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    Model model;
    Test::init_print({Test::cube(10.)}, print, model, config);
    const auto error = print.validate();
    CAPTURE(nozzle, diameter, error.string);
    if ((diameter > 2.5) == (nozzle == nvtTPU285))
        CHECK(error.string.empty());
    else
        CHECK(error.string == "The selected nozzle cannot print this filament diameter.");

    // The dedicated-path rule must not change another printer's 2.85 mm support.
    config.option<ConfigOptionStrings>("extruder_variant_list")->values = {"Direct Drive Standard"};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values = {nvtStandard};
    config.option<ConfigOptionStrings>("printer_extruder_variant")->values = {"Direct Drive Standard"};
    config.option<ConfigOptionInts>("filament_volume_map")->values = {nvtStandard};
    Print ordinary_print;
    Model ordinary_model;
    Test::init_print({Test::cube(10.)}, ordinary_print, ordinary_model, config);
    const auto ordinary_error = ordinary_print.validate();
    CAPTURE(ordinary_error.string);
    CHECK(ordinary_error.string.empty());
}

TEST_CASE("The P3C system presets slice TPU285 using the 2.85 mm filament cross section", "[TPU285]")
{
    PresetBundle library;
    library.load_vendor_configs_from_json(PROFILES_DIR, "OrcaFilamentLibrary", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, nullptr, false);
    PresetBundle bundle;
    bundle.load_vendor_configs_from_json(PROFILES_DIR, "BBL", PresetBundle::LoadSystem,
        ForwardCompatibilitySubstitutionRule::Disable, &library, false);
    REQUIRE(bundle.error_count() == 0);
    const Preset *printer_preset = bundle.printers.find_preset("Bambu Lab P3C 0.4 nozzle", false);
    const Preset *process_preset = bundle.prints.find_preset("0.20mm Standard @BBL P3C", false);
    const Preset *filament_preset = bundle.filaments.find_preset("Bambu TPU 75A(2.85mm) @BBL P3C", false);
    REQUIRE(printer_preset);
    REQUIRE(process_preset);
    REQUIRE(filament_preset);
    Preset printer = *printer_preset;
    Preset process = *process_preset;
    std::vector<Preset> filaments = {*filament_preset};
    DynamicPrintConfig project;
    project.set_deserialize_strict("nozzle_volume_type", "TPU285");
    project.option<ConfigOptionStrings>("extruder_nozzle_stats", true)->values = {"TPU285#1"};
    project.set_deserialize_strict("filament_map_mode", "Manual");
    DynamicPrintConfig config = PresetBundle::construct_full_config(printer, process, project, filaments, true,
        std::vector<int>{1}, std::vector<int>{nvtTPU285});
    REQUIRE_THAT(config.opt_float("filament_diameter", 0), Catch::Matchers::WithinAbs(2.85, 1e-6));
    REQUIRE(config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values == std::vector<int>{nvtTPU285});

    // Remove machine preparation extrusions from the measurement, retain the real
    // printer, process and material extrusion parameters.
    config.set_deserialize_strict({{"machine_start_gcode", ""}, {"machine_end_gcode", ""},
        {"layer_change_gcode", ""}, {"change_filament_gcode", ""}, {"time_lapse_gcode", ""},
        {"enable_prime_tower", "0"}, {"use_relative_e_distances", "1"},
        {"retraction_length", "0"}, {"filament_retraction_length", "0"},
        {"wipe", "0"}, {"filament_wipe", "0"}});
    auto extruded_length = [](const std::string &gcode) {
        double total = 0.;
        GCodeReader reader;
        reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
            if ((line.cmd_is("G1") || line.cmd_is("G2") || line.cmd_is("G3")) &&
                line.has_e() && line.e() > 0.f && line.dist_XY(self) > 0.f)
                total += line.e();
        });
        return total;
    };
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    Model model;
    Test::init_print({Test::cube(10.)}, print, model, config);
    const auto error = print.validate();
    CAPTURE(error.string);
    REQUIRE(error.string.empty());
    const std::string gcode = Test::gcode(print);
    CHECK(gcode.find("TPU285") != std::string::npos);
    const double tpu_length = extruded_length(gcode);
    REQUIRE(tpu_length > 0.);
    // An otherwise identical reference slice measures the inverse area law for E.
    // Disable the dedicated-path gate only in this synthetic reference printer.
    config.option<ConfigOptionStrings>("printer_extruder_variant")->values = {"Direct Drive Standard"};
    config.option<ConfigOptionStrings>("extruder_variant_list")->values = {"Direct Drive Standard"};
    config.option<ConfigOptionStrings>("filament_extruder_variant")->values = {"Direct Drive Standard"};
    config.option<ConfigOptionEnumsGeneric>("nozzle_volume_type")->values = {nvtStandard};
    config.option<ConfigOptionStrings>("extruder_nozzle_stats")->values = {"Standard#1"};
    config.option<ConfigOptionInts>("filament_volume_map")->values = {nvtStandard};
    config.option<ConfigOptionFloats>("filament_diameter")->values = {1.75};
    Print reference_print;
    reference_print.set_machine(Machine::from_bambu_flag(true));
    Model reference_model;
    Test::init_print({Test::cube(10.)}, reference_print, reference_model, config);
    const auto reference_error = reference_print.validate();
    CAPTURE(reference_error.string);
    REQUIRE(reference_error.string.empty());
    const double reference_length = extruded_length(Test::gcode(reference_print));
    CHECK_THAT(tpu_length / reference_length, Catch::Matchers::WithinRel(std::pow(1.75 / 2.85, 2), 0.01));
}
