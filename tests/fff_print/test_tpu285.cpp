#include <catch2/catch_all.hpp>
#include "catch2/catch_test_macros.hpp"
#include "catch2/generators/catch_generators.hpp"
#include "catch2/catch_message.hpp"
#include "catch2/matchers/catch_matchers.hpp"
#include "catch2/matchers/catch_matchers_floating_point.hpp"
#include "test_helpers.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/ToolOrdering.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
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

TEST_CASE("A rack needs the right filament path and nozzle size on the same installed hotend", "[TPU285][Regression]")
{
    const bool tpu = GENERATE(false, true);
    const bool swap = GENERATE(false, true);
    auto config = Test::multifilament_config(1, {
        {"layer_change_gcode", "G92 E0"}, {"handle_hotend_as_extruder", "1"},
        {"nozzle_diameter", "0.4"}, {"extruder_max_nozzle_count", "2"},
        {"nozzle_volume_type", "Hybrid"}, {"extruder_nozzle_stats", "Standard#1|TPU285#1"},
        {"extruder_nozzle_count", "2"}, {"extruder_nozzle_slot", "0,1"},
        {"extruder_nozzle_volume_type", "TPU285,Standard"},
        {"extruder_nozzle_diameter", swap ? "0.4,0.6" : "0.6,0.4"},
        {"filament_diameter", tpu ? "2.85" : "1.75"}, {"filament_map_mode", "Auto For Match"}
    });
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {"Direct Drive Standard,Direct Drive TPU285"};
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    Model model;
    Test::init_print({Test::cube(10.)}, print, model, config);
    const auto error = print.validate();
    CAPTURE(tpu, swap, error.string);
    if (tpu == swap)
        CHECK(error.string.empty());
    else
        CHECK(error.opt_key == "filament_diameter");
}

TEST_CASE("Manual flow assignments must fit the filament while Auto can replace them", "[TPU285][Regression]")
{
    const auto mode = GENERATE(fmmManual, fmmNozzleManual, fmmAutoForFlush);
    const auto flow = GENERATE(nvtTPU285, nvtStandard);
    auto config = Test::multifilament_config(2, {
        {"layer_change_gcode", "G92 E0"}, {"handle_hotend_as_extruder", "1"},
        {"extruder_max_nozzle_count", "2"}, {"nozzle_volume_type", "Hybrid"},
        {"extruder_nozzle_stats", "Standard#1|TPU285#1"}, {"filament_diameter", "2.85,1.75"},
        {"filament_map", "1,1"}
    });
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {"Direct Drive Standard,Direct Drive TPU285"};
    config.option<ConfigOptionEnum<FilamentMapMode>>("filament_map_mode", true)->value = mode;
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {flow, nvtStandard};
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    Model model;
    Test::init_print({Test::cube(10.)}, print, model, config);
    const auto error = print.validate();
    CAPTURE(mode, flow, error.string);
    if (mode != fmmAutoForFlush && flow == nvtStandard)
        CHECK(error.opt_key == "filament_volume_map");
    else
        CHECK(error.string.empty());
}

TEST_CASE("A short rack flow map keeps the chosen flow without copying it to the next filament", "[TPU285][Regression]")
{
    const bool tpu_first = GENERATE(false, true);
    const auto pinned = tpu_first ? nvtTPU285 : nvtHighFlow;
    auto config = Test::multifilament_config(3, {
        {"layer_change_gcode", "G92 E0"}, {"handle_hotend_as_extruder", "1"}, {"enable_prime_tower", "0"},
        {"extruder_max_nozzle_count", "3"}, {"nozzle_volume_type", "Hybrid"},
        {"extruder_nozzle_stats", "Standard#1|High Flow#1|TPU285#1"},
        {"extruder_nozzle_count", "3"}, {"extruder_nozzle_slot", "0,1,2"},
        {"extruder_nozzle_diameter", "0.4,0.4,0.4"}, {"extruder_nozzle_volume_type", "TPU285,Standard,High Flow"},
        {"filament_diameter", tpu_first ? "2.85,1.75,2.85" : "1.75,2.85,2.85"}, {"filament_map", "1,1,1"},
        {"outer_wall_filament_id", 2}, {"inner_wall_filament_id", 2}, {"filament_map_mode", "Manual"}
    });
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {
        "Direct Drive Standard,Direct Drive High Flow,Direct Drive TPU285"};
    config.option<ConfigOptionInts>("filament_volume_map", true)->values = {pinned};
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    Model model;
    Test::init_print({Test::cube(10.)}, print, model, config);
    const auto error = print.validate();
    CAPTURE(tpu_first, error.string, print.config().filament_volume_map.values);
    REQUIRE(error.string.empty());
    REQUIRE(print.config().filament_volume_map.size() == 3);
    CHECK(print.config().filament_volume_map.values.front() == pinned);
    CHECK(print.config().filament_volume_map.values.back() == nvtHybrid);
    const auto result = ToolOrdering::get_recommended_filament_maps(
        {{0, 1, 2}}, &print, fmmManual, {}, {}, print.get_filament_unprintable_flow({0, 1, 2}));
    const auto first = result.get_first_nozzle_for_filament(0);
    const auto second = result.get_first_nozzle_for_filament(1);
    const auto extra = result.get_first_nozzle_for_filament(2);
    REQUIRE(first.has_value());
    REQUIRE(second.has_value());
    REQUIRE(extra.has_value());
    CHECK(first->volume_type == pinned);
    CHECK(second->volume_type == (tpu_first ? nvtStandard : nvtTPU285));
    // A second TPU filament uses a virtual hotend copied from the only physical TPU285 slot.
    CHECK(extra->volume_type == nvtTPU285);
}

TEST_CASE("A rack with no installed hotend reports missing hardware before filament size", "[TPU285]")
{
    auto config = Test::multifilament_config(1, {
        {"layer_change_gcode", "G92 E0"}, {"handle_hotend_as_extruder", "1"},
        {"extruder_max_nozzle_count", "2"}, {"nozzle_volume_type", "Standard"},
        {"extruder_nozzle_stats", "Standard#2"}, {"filament_diameter", "2.85"}, {"filament_map_mode", "Auto For Flush"}
    });
    config.option<ConfigOptionStrings>("extruder_variant_list", true)->values = {"Direct Drive Standard,Direct Drive TPU285"};
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    ReportedCapabilities reported;
    MachineTopology::Nozzle empty;
    empty.installed = false;
    reported.nozzles.push_back(empty);
    print.set_reported_capabilities(reported);
    Model model;
    Test::init_print({Test::cube(10.)}, print, model, config);
    REQUIRE_FALSE(print.topology()->nozzles.front().installed);
    CHECK(print.validate().opt_key == "nozzle_diameter");
}

TEST_CASE("Dedicated filament paths use the same diameter cutoff for variant filtering and grouping", "[TPU285]")
{
    DynamicPrintConfig config;
    config.option<ConfigOptionFloats>("filament_diameter", true)->values = {2.5, 2.85, 0., 1.75};
    const auto blocked = filament_unprintable_flow(config, {"Direct Drive Standard", "Direct Drive TPU285"}, {0, 1, 2});
    REQUIRE(blocked.count(0) == 1);
    CHECK(blocked.at(0).count(nvtTPU285) == 1);
    REQUIRE(blocked.count(1) == 1);
    CHECK(blocked.at(1).count(nvtStandard) == 1);
    CHECK(blocked.count(2) == 0);
    CHECK(blocked.count(3) == 0);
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
