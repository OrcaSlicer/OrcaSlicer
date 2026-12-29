// The commands GCodeWriter spells differently for each firmware flavor, and for a Bambu machine on any
// flavor. The G-code sweep never reaches most of them (no shipped preset enables power-loss recovery or
// input shaping, or pressure advance on a Bambu printer, and several flavors are not shipped), so these
// pin each flavor's command and its parameters.

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/FirmwareDialect.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCodeWriter.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "test_helpers.hpp"

#include <algorithm>
#include <cstddef>
#include <set>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;
using Catch::Matchers::ContainsSubstring;
using Catch::Matchers::StartsWith;

namespace {

GCodeFlavor any_flavor() { return GCodeFlavor(GENERATE(range(int(gcfMarlinLegacy), int(gcfNoExtrusion) + 1))); }

// The command a line holds: what comes before its comment, without trailing spaces or the line end.
std::string command(const std::string &line)
{
    std::string out = line.substr(0, line.find(';'));
    out.erase(out.find_last_not_of(" \n") + 1);
    return out;
}

GCodeWriter writer_for(GCodeFlavor flavor, bool bambu)
{
    GCodeWriter writer;
    writer.set_is_bbl_machine(bambu);
    writer.config.gcode_flavor.value = flavor;
    return writer;
}

// The flavors whose machine limits the writer applies to acceleration and jerk.
bool applies_machine_limits(GCodeFlavor flavor)
{
    return flavor == gcfMarlinLegacy || flavor == gcfMarlinFirmware || flavor == gcfKlipper || flavor == gcfRepRapFirmware;
}

// A writer with machine limits: print acceleration 5000 (X 6000, Y 4000), travel 7000, jerk X 9, Y 8, Z 3,
// E 2.5, junction deviation 0.05.
GCodeWriter limited_writer_for(GCodeFlavor flavor, bool bambu, bool accel_to_decel)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("gcode_flavor", new ConfigOptionEnum<GCodeFlavor>(flavor));
    config.set_key_value("accel_to_decel_enable", new ConfigOptionBool(accel_to_decel));
    config.set_key_value("accel_to_decel_factor", new ConfigOptionPercent(50));
    const std::vector<std::pair<const char *, double>> limits = {
        {"machine_max_acceleration_extruding", 5000}, {"machine_max_acceleration_x", 6000}, {"machine_max_acceleration_y", 4000},
        {"machine_max_acceleration_travel", 7000},    {"machine_max_jerk_x", 9},            {"machine_max_jerk_y", 8},
        {"machine_max_jerk_z", 3},                    {"machine_max_jerk_e", 2.5},          {"machine_max_junction_deviation", 0.05}};
    for (const auto &[key, value] : limits) {
        std::vector<double> &values = config.option<ConfigOptionFloats>(key)->values;
        std::fill(values.begin(), values.end(), value);
    }
    PrintConfig print_config;
    print_config.apply(config, true);
    GCodeWriter writer;
    writer.set_is_bbl_machine(bambu);
    writer.apply_print_config(print_config);
    return writer;
}

// Restores the process-wide comment switch the writer reads.
struct FullCommentsScope
{
    explicit FullCommentsScope(bool on) : saved(GCodeWriter::full_gcode_comment) { GCodeWriter::full_gcode_comment = on; }
    ~FullCommentsScope() { GCodeWriter::full_gcode_comment = saved; }
    FullCommentsScope(const FullCommentsScope &)            = delete;
    FullCommentsScope &operator=(const FullCommentsScope &) = delete;
    bool saved;
};

} // namespace

TEST_CASE("Pressure advance is spelled by the flavor, or by Bambu on any flavor", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = any_flavor();
    const bool        bambu  = GENERATE(false, true);
    const int         tool   = GENERATE(-1, 0, 2);
    CAPTURE(int(flavor), bambu, tool);
    std::string expected;
    if (bambu)
        expected = "M900 K0.05 L1000 M10";
    else if (flavor == gcfKlipper)
        expected = "SET_PRESSURE_ADVANCE ADVANCE=0.05" +
                   (tool > 0 ? " EXTRUDER=extruder" + std::to_string(tool) : tool == 0 ? std::string(" EXTRUDER=extruder") : std::string());
    else if (flavor == gcfRepRapFirmware)
        expected = "M572 D" + std::to_string(tool >= 0 ? tool : 0) + " S0.05";
    else if (flavor == gcfRepetier)
        expected = "M233 X0.05 Y0.05";
    else if (flavor == gcfMarlinFirmware)
        expected = "M900 K0.05" + (tool >= 0 ? " T" + std::to_string(tool) : std::string());
    else
        expected = "M900 K0.05";
    CHECK(command(writer_for(flavor, bambu).set_pressure_advance(0.05, tool)) == expected);
    CHECK(writer_for(flavor, bambu).set_pressure_advance(-0.01, tool).empty());
}

TEST_CASE("Power-loss recovery is spelled by Bambu or Marlin 2 and left out elsewhere", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor          flavor = any_flavor();
    const bool                 bambu  = GENERATE(false, true);
    const PowerLossRecoveryMode mode  = GENERATE(PowerLossRecoveryMode::Enable, PowerLossRecoveryMode::Disable,
                                                 PowerLossRecoveryMode::PrinterConfiguration);
    CAPTURE(int(flavor), bambu, int(mode));
    const std::string value = mode == PowerLossRecoveryMode::Enable ? "1" : "0";
    std::string       expected;
    if (mode != PowerLossRecoveryMode::PrinterConfiguration) {
        if (bambu)
            expected = "M1003 S" + value;
        else if (flavor == gcfMarlinFirmware)
            expected = "M413 S" + value;
    }
    CHECK(command(writer_for(flavor, bambu).enable_power_loss_recovery(mode)) == expected);
}

TEST_CASE("Print and travel acceleration are spelled and clamped by the flavor", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor         = any_flavor();
    const bool        bambu          = GENERATE(false, true);
    const bool        accel_to_decel = GENERATE(false, true);
    CAPTURE(int(flavor), bambu, accel_to_decel);
    GCodeWriter writer = limited_writer_for(flavor, bambu, accel_to_decel);

    // Klipper caps print acceleration at the smallest of the extruding, X and Y limits.
    const std::string print = command(writer.set_print_acceleration(4500));
    const std::string print_value = flavor == gcfKlipper ? "4000" : "4500";
    if (flavor == gcfRepetier)
        CHECK(print == "M201 X4500 Y4500");
    else if (flavor == gcfRepRapFirmware || flavor == gcfMarlinFirmware)
        CHECK(print == "M204 P4500");
    else if (flavor == gcfKlipper) {
        CHECK_THAT(print, StartsWith("SET_VELOCITY_LIMIT ACCEL=" + print_value));
        CHECK((print.find(" ACCEL_TO_DECEL=") != std::string::npos) == accel_to_decel);
    } else
        CHECK(print == "M204 S4500");

    // Only Repetier, RepRapFirmware and Marlin 2 set travel acceleration apart; the last two clamp it.
    CHECK(GCodeWriter::supports_separate_travel_acceleration(flavor) ==
          (flavor == gcfRepetier || flavor == gcfRepRapFirmware || flavor == gcfMarlinFirmware));
    const std::string travel = command(writer.set_travel_acceleration(8000));
    if (flavor == gcfRepetier)
        CHECK(travel == "M202 X8000 Y8000");
    else if (flavor == gcfRepRapFirmware || flavor == gcfMarlinFirmware)
        CHECK(travel == "M204 T7000");
    else if (flavor == gcfKlipper)
        CHECK_THAT(travel, StartsWith("SET_VELOCITY_LIMIT ACCEL=8000"));
    else
        CHECK(travel == "M204 S8000");
}

TEST_CASE("Jerk is spelled and clamped by the flavor, and a Bambu machine adds its Z and E jerk", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = any_flavor();
    const bool        bambu  = GENERATE(false, true);
    CAPTURE(int(flavor), bambu);
    GCodeWriter writer = limited_writer_for(flavor, bambu, false);
    CHECK(writer.set_jerk_xy(0.005).empty());

    const bool  limited = applies_machine_limits(flavor);
    std::string expected;
    if (flavor == gcfKlipper)
        expected = "SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY=8";
    else if (flavor == gcfRepetier)
        expected = "M207 X10";
    else
        expected = limited ? "M205 X9 Y8" : "M205 X10 Y10";
    if (bambu)
        expected += " Z3 E2.5";
    CHECK(command(writer.set_jerk_xy(10)) == expected);
}

TEST_CASE("Only Klipper sets acceleration and jerk in one command", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = any_flavor();
    const bool        bambu  = GENERATE(false, true);
    CAPTURE(int(flavor), bambu);
    GCodeWriter writer = limited_writer_for(flavor, bambu, false);
    if (flavor == gcfKlipper) {
        const std::string both = command(writer.set_accel_and_jerk(4500, 10));
        CHECK_THAT(both, StartsWith("SET_VELOCITY_LIMIT ACCEL=4000"));
        CHECK_THAT(both, ContainsSubstring(" SQUARE_CORNER_VELOCITY=8"));
    } else
        CHECK_THROWS(writer.set_accel_and_jerk(4500, 10));
}

TEST_CASE("Only Marlin 2 sets junction deviation, clamped to the machine limit", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = any_flavor();
    const bool        bambu  = GENERATE(false, true);
    CAPTURE(int(flavor), bambu);
    GCodeWriter writer = limited_writer_for(flavor, bambu, false);
    CHECK(command(writer.set_junction_deviation(0.02)) == (flavor == gcfMarlinFirmware ? "M205 J0.020" : ""));
    CHECK(command(writer.set_junction_deviation(0.08)) == (flavor == gcfMarlinFirmware ? "M205 J0.050" : ""));
}

TEST_CASE("Input shaping is spelled by Klipper, RepRapFirmware and Marlin 2 and refused elsewhere", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = any_flavor();
    const bool        bambu  = GENERATE(false, true);
    CAPTURE(int(flavor), bambu);
    const GCodeWriter writer = writer_for(flavor, bambu);
    if (flavor == gcfKlipper) {
        CHECK(command(writer.set_input_shaping('X', 0.1f, 40.f, "MZV")) == "SET_INPUT_SHAPER SHAPER_TYPE=MZV SHAPER_FREQ_X=40.00 DAMPING_RATIO_X=0.100");
        CHECK(command(writer.set_input_shaping('X', 0.1f, 40.f, "Disable")) ==
              "SET_INPUT_SHAPER SHAPER_FREQ_X=0.00 SHAPER_FREQ_Y=0.00 DAMPING_RATIO_X=0.000 DAMPING_RATIO_Y=0.000");
        CHECK(command(writer.set_input_shaping('A', 0.1f, 40.f, "MZV")) ==
              "SET_INPUT_SHAPER SHAPER_TYPE=MZV SHAPER_FREQ_X=40.00 SHAPER_FREQ_Y=40.00 DAMPING_RATIO_X=0.100 DAMPING_RATIO_Y=0.100");
    } else if (flavor == gcfRepRapFirmware) {
        CHECK(command(writer.set_input_shaping('X', 0.1f, 40.f, "MZV")) == "M593 P\"MZV\" F40.00 S0.100");
        CHECK(command(writer.set_input_shaping('X', 0.1f, 40.f, "Disable")) == "M593 F0.00 S0.000");
    } else if (flavor == gcfMarlinFirmware) {
        CHECK(command(writer.set_input_shaping('X', 0.1f, 40.f, "MZV")) == "M593 X F40.00 D0.100");
        CHECK(command(writer.set_input_shaping('X', 0.1f, 40.f, "Disable")) == "M593 F0.00 D0.000");
    } else
        CHECK_THROWS(writer.set_input_shaping('X', 0.1f, 40.f, "MZV"));
}

TEST_CASE("Machine limits are written by Marlin and RepRapFirmware in their own units and commands", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = GENERATE(gcfMarlinLegacy, gcfMarlinFirmware, gcfRepRapFirmware, gcfKlipper, gcfRepetier);
    CAPTURE(int(flavor));
    DynamicPrintConfig defaults;
    defaults.set_key_value("gcode_flavor", new ConfigOptionEnum<GCodeFlavor>(flavor));
    const std::string gcode = Slic3r::Test::slice({Slic3r::Test::cube(20)}, {
        {"gcode_flavor", defaults.opt_serialize("gcode_flavor")},
        {"emit_machine_limits_to_gcode", "1"},
        {"machine_start_gcode", ""},
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"machine_max_acceleration_x", "500,600"},
        {"machine_max_acceleration_y", "700,800"},
        {"machine_max_acceleration_z", "100,200"},
        {"machine_max_acceleration_e", "5000,6000"},
        {"machine_max_acceleration_extruding", "1200,1300"},
        {"machine_max_acceleration_retracting", "1400,1500"},
        {"machine_max_acceleration_travel", "1600,1700"},
        {"machine_max_speed_x", "100,100"},
        {"machine_max_speed_y", "110,110"},
        {"machine_max_speed_z", "10,10"},
        {"machine_max_speed_e", "50,50"},
        {"machine_max_jerk_x", "8,8"},
        {"machine_max_jerk_y", "9,9"},
        {"machine_max_jerk_z", "0.4,0.4"},
        {"machine_max_jerk_e", "5,5"},
        {"input_shaping_emit", "1"},
        {"input_shaping_type", "MZV"},
        {"input_shaping_freq_x", "40"},
        {"input_shaping_freq_y", "38"},
        {"input_shaping_damp_x", "0.1"},
        {"input_shaping_damp_y", "0.12"},
    });
    const auto has = [&gcode](const std::string &token) { return gcode.find(token) != std::string::npos; };

    if (flavor == gcfKlipper || flavor == gcfRepetier) {
        CHECK_FALSE(has("M201 X500 Y700 Z100 E5000"));
        return;
    }
    CHECK(has("M201 X500 Y700 Z100 E5000"));
    if (flavor == gcfRepRapFirmware) {
        // RepRapFirmware takes speeds and jerk in mm/min, sets no retract acceleration, and shapes all axes at once.
        CHECK(has("M203 X6000 Y6600 Z600 E3000"));
        CHECK(has("M204 P1200 T1600"));
        CHECK(has("M566 X480.00 Y540.00 Z24.00 E300.00"));
        CHECK(has("M593 P\"MZV\" F40.00 S0.100"));
        CHECK_FALSE(has("F38.00"));
        return;
    }
    CHECK(has("M203 X100 Y110 Z10 E50"));
    CHECK(has("M205 X8.00 Y9.00 Z0.40 E5.00"));
    if (flavor == gcfMarlinLegacy) {
        // Marlin legacy has no separate travel acceleration: travel gets the printing value. It has no input shaping.
        CHECK(has("M204 P1200 R1400 T1200"));
        CHECK_FALSE(has("M593"));
    } else {
        CHECK(has("M204 P1200 R1400 T1600"));
        CHECK(has("M593 X F40.00 D0.100"));
        CHECK(has("M593 Y F38.00 D0.120"));
    }
}

TEST_CASE("Nozzle temperature is spelled by the flavor, waiting where the firmware can", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = any_flavor();
    const bool        wait   = GENERATE(false, true);
    const int         tool   = GENERATE(-1, 1);
    CAPTURE(int(flavor), wait, tool);
    const std::string gcode = GCodeWriter::set_temperature(215, flavor, wait, tool);

    // MakerWare and Sailfish cannot wait for a temperature from the G-code.
    if (wait && (flavor == gcfMakerWare || flavor == gcfSailfish)) {
        CHECK(gcode.empty());
        return;
    }
    // Teacup and RepRapFirmware wait with a separate M116; RepRapFirmware sets temperatures with G10.
    const bool        waits_with_m116 = flavor == gcfTeacup || flavor == gcfRepRapFirmware;
    const std::string code            = wait && !waits_with_m116 ? "M109" : flavor == gcfRepRapFirmware ? "G10" : "M104";
    const std::string value           = flavor == gcfMach3 || flavor == gcfMachinekit ? "P215" : "S215";
    const std::string tool_word       = tool == -1 ? "" : flavor == gcfRepRapFirmware ? " P1" : " T1";
    const std::string first_line      = gcode.substr(0, gcode.find('\n') + 1);
    CHECK(command(first_line) == code + " " + value + tool_word);
    CHECK(command(gcode.substr(first_line.size())) == (wait && waits_with_m116 ? "M116" : ""));
}

TEST_CASE("The part cooling fan is spelled by the flavor after the minimum PWM is applied", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor   = any_flavor();
    const bool        comments = GENERATE(false, true);
    CAPTURE(int(flavor), comments);
    FullCommentsScope scope(comments);
    const bool makerware = flavor == gcfMakerWare || flavor == gcfSailfish;

    // Off stays off whatever the minimum PWM.
    CHECK(command(GCodeWriter::set_fan(flavor, 0, 30)) == (makerware ? "M127" : "M106 S0"));
    // 10 % is raised to the 30 % minimum: 255.5 * 30 / 100 = 76 on the 0-255 scale.
    const std::string on = makerware ? "M126" : flavor == gcfMach3 || flavor == gcfMachinekit ? "M106 P76" : "M106 S76";
    CHECK(command(GCodeWriter::set_fan(flavor, 10, 30)) == on);
}

namespace {

// The commands of a block of G-code, one per line, without comments; empty lines left out.
std::vector<std::string> commands(const std::string &gcode)
{
    std::vector<std::string> out;
    size_t                   start = 0;
    while (start < gcode.size()) {
        const size_t end = std::min(gcode.find('\n', start), gcode.size());
        if (std::string line = command(gcode.substr(start, end - start)); !line.empty())
            out.push_back(std::move(line));
        start = end + 1;
    }
    return out;
}

} // namespace

TEST_CASE("Firmware retraction and the E reset are spelled by the flavor", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = any_flavor();
    CAPTURE(int(flavor));
    PrintConfig config;
    config.gcode_flavor.value             = flavor;
    config.use_firmware_retraction.value  = true;
    config.use_relative_e_distances.value = false;
    config.filament_diameter.values       = {1.75};
    config.filament_map.values            = {1};
    GCodeWriter writer;
    writer.apply_print_config(config);
    writer.set_extruders({0});
    writer.set_extruder(0);

    // Machinekit retracts with G22/G23, the rest with G10/G11; MakerWare also turns the extruder off and on.
    const bool              machinekit = flavor == gcfMachinekit;
    const bool              makerware  = flavor == gcfMakerWare;
    std::vector<std::string> retract   = {machinekit ? "G22" : "G10"};
    if (makerware)
        retract.push_back("M103");
    CHECK(commands(writer.retract()) == retract);
    const std::vector<std::string> unretract = commands(writer.unretract());
    REQUIRE_FALSE(unretract.empty());
    CHECK(unretract.front() == (makerware ? "M101" : machinekit ? "G23" : "G11"));

    // Mach3, MakerWare and Sailfish never reset E; the rest do with absolute E.
    const bool resets_e = flavor != gcfMach3 && flavor != gcfMakerWare && flavor != gcfSailfish;
    CHECK(command(writer.reset_e(true)) == (resets_e ? "G92 E0" : ""));
}

TEST_CASE("Marlin needs G92 E0 at each layer with relative E, except on a Bambu machine", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = any_flavor();
    const bool        bambu  = GENERATE(false, true);
    CAPTURE(int(flavor), bambu);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_key_value("gcode_flavor", new ConfigOptionEnum<GCodeFlavor>(flavor));
    config.set_deserialize_strict({{"use_relative_e_distances", "1"}, {"layer_change_gcode", ""}, {"before_layer_change_gcode", ""}});
    Model model;
    Print print;
    Slic3r::Test::init_print({Slic3r::Test::cube(20)}, print, model, config);
    print.set_machine(Machine::from_bambu_flag(bambu));
    const bool needs_reset = (flavor == gcfMarlinLegacy || flavor == gcfMarlinFirmware) && !bambu;
    CHECK((print.validate().string.find("Relative extruder addressing") != std::string::npos) == needs_reset);
}

TEST_CASE("A tool change is spelled by the flavor, by Bambu's M1020, or by the manual change tag", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor = any_flavor();
    const bool        bambu  = GENERATE(false, true);
    const bool        manual = GENERATE(false, true);
    CAPTURE(int(flavor), bambu, manual);
    PrintConfig config;
    config.gcode_flavor.value             = flavor;
    config.manual_filament_change.value   = manual;
    config.use_relative_e_distances.value = false;
    config.filament_diameter.values       = {1.75, 1.75};
    config.filament_map.values            = {1, 1};
    GCodeWriter writer;
    writer.set_is_bbl_machine(bambu);
    writer.apply_print_config(config);

    const std::string prefix = flavor == gcfMakerWare ? "M135 T" : flavor == gcfSailfish ? "M108 T" : "T";
    {
        // A print using both filaments changes tools.
        writer.set_extruders({0, 1});
        const std::string gcode = writer.toolchange(1, 0);
        if (manual)
            CHECK_THAT(gcode, StartsWith(";")); // the manual change tag is a comment line
        else
            CHECK(commands(gcode).front() == (bambu ? "M1020 S1 H0" : prefix + "1"));
    }
    {
        // A print using one of several filaments on one extruder names it, except on a Bambu machine, whose
        // change template loads it.
        GCodeWriter single;
        single.set_is_bbl_machine(bambu);
        single.apply_print_config(config);
        single.set_extruders({0});
        const std::string gcode = single.toolchange(0, 0);
        if (bambu)
            CHECK(gcode.empty());
        else if (manual)
            CHECK_THAT(gcode, StartsWith(";"));
        else
            CHECK(commands(gcode).front() == prefix + "0");
    }
}

TEST_CASE("The start, the end and the progress lines are written as the flavor takes them", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor     = any_flavor();
    const bool        relative_e = GENERATE(false, true);
    CAPTURE(int(flavor), relative_e);
    PrintConfig config;
    config.gcode_flavor.value             = flavor;
    config.use_relative_e_distances.value = relative_e;
    config.disable_m73.value              = false;
    GCodeWriter writer;
    writer.apply_print_config(config);

    // Every flavor but MakerWare sets millimetres and absolute positioning; most also set the extrusion mode.
    const bool sets_extrusion_mode = flavor != gcfMakerWare && flavor != gcfSailfish && flavor != gcfMach3 &&
                                     flavor != gcfMachinekit && flavor != gcfNoExtrusion;
    std::vector<std::string> start;
    if (flavor != gcfMakerWare) {
        start.push_back("G90");
        start.push_back("G21");
    }
    if (sets_extrusion_mode) {
        start.push_back(relative_e ? "M83" : "M82");
        if (!relative_e)
            start.push_back("G92 E0");
    }
    CHECK(commands(writer.preamble()) == start);

    // Only Machinekit ends the program with M2.
    CHECK(command(writer.postamble()) == (flavor == gcfMachinekit ? "M2" : ""));

    // Only MakerWare and Sailfish take progress lines from the slicer.
    const bool progress = flavor == gcfMakerWare || flavor == gcfSailfish;
    CHECK(command(writer.update_progress(1, 3, false)) == (progress ? "M73 P33" : ""));
}

TEST_CASE("Objects are labelled for skipping in the firmware's own commands", "[GCodeWriter][FirmwareDialect]")
{
    const GCodeFlavor flavor  = GENERATE(gcfMarlinLegacy, gcfMarlinFirmware, gcfRepRapFirmware, gcfKlipper, gcfRepetier);
    const bool        bambu   = GENERATE(false, true);
    const bool        exclude = GENERATE(false, true);
    CAPTURE(int(flavor), bambu, exclude);
    DynamicPrintConfig flavor_config;
    flavor_config.set_key_value("gcode_flavor", new ConfigOptionEnum<GCodeFlavor>(flavor));
    Print print;
    Model model;
    Slic3r::Test::place_two_cubes_apart(20, {{"gcode_flavor", flavor_config.opt_serialize("gcode_flavor")},
                                             {"exclude_object", exclude ? "1" : "0"}},
                                        print, model);
    print.set_machine(Machine::from_bambu_flag(bambu));
    const std::string gcode = Slic3r::Test::gcode(print);
    const auto        has   = [&gcode](const std::string &token) { return gcode.find(token) != std::string::npos; };

    // A Bambu printer labels every object, whatever exclude_object says, with M624 and M625 and no definitions.
    if (bambu) {
        CHECK(has("; model label id: "));
        CHECK(has("; start printing object, unique label id: "));
        // A layer's timelapse moves are wrapped in the labels of the objects on it, so skipping one skips them.
        CHECK(has("; object ids of layer "));
        CHECK(has("\nM624 "));
        CHECK(has("\nM625\n"));
        CHECK_FALSE(has("EXCLUDE_OBJECT"));
        CHECK_FALSE(has("M486"));
        return;
    }
    CHECK_FALSE(has("\nM624 "));
    const bool klipper = flavor == gcfKlipper;
    const bool m486    = flavor == gcfMarlinLegacy || flavor == gcfMarlinFirmware || flavor == gcfRepRapFirmware;
    CHECK(has("EXCLUDE_OBJECT_DEFINE NAME=") == (exclude && klipper));
    CHECK(has("EXCLUDE_OBJECT_START NAME=") == (exclude && klipper));
    CHECK(has("EXCLUDE_OBJECT_END NAME=") == (exclude && klipper));
    CHECK(has("M486 S-1") == (exclude && m486));
    CHECK(has("M486 S1\n") == (exclude && m486)); // the second object starts
    // RepRapFirmware names an object on the same line; Marlin on a line of its own.
    CHECK(has("\nM486 A") == (exclude && m486 && flavor != gcfRepRapFirmware));
    CHECK(has(" A\"") == (exclude && flavor == gcfRepRapFirmware));
}

namespace {

// What a two-filament slice with a prime tower writes, with settings that make the tower ramm, cool and wait on
// a single extruder: the tower writers' own commands, on top of the flavor's.
enum class TowerCase {
    Ramming,   // single-extruder multi-material with ramming, a toolchange delay and the extruder current raised
    Monitored, // Ramming on a Prusa MK4 with the MMU, which also pauses the filament sensor
    Interface  // Ramming with tower interface temperatures, so the toolchange sets a temperature and strips one
};

std::string tower_gcode(GCodeFlavor flavor, const std::string &tower_type, bool bambu, TowerCase tower_case)
{
    DynamicPrintConfig config = Slic3r::Test::multifilament_config(2, {
        {"sparse_infill_filament_id", 1},
        {"internal_solid_filament_id", 1},
        {"top_surface_filament_id", 1},
        {"bottom_surface_filament_id", 1},
        {"outer_wall_filament_id", 2},
        {"inner_wall_filament_id", 2},
        {"enable_prime_tower", true},
        {"wipe_tower_x", 50},
        {"wipe_tower_y", 50},
        {"layer_height", 0.3},
        {"gcode_flavor", ConfigOptionEnum<GCodeFlavor>::get_enum_names()[int(flavor)]},
        {"wipe_tower_type", tower_type},
        {"single_extruder_multi_material", "1"},
        {"enable_filament_ramming", "1"},
        {"filament_toolchange_delay", "2,2"},
        {"high_current_on_filament_swap", "1"},
    });
    if (tower_case == TowerCase::Monitored)
        config.set_deserialize_strict({{"printer_notes", "PRINTER_MODEL_MK4 MMU"}});
    if (tower_case == TowerCase::Interface)
        config.set_deserialize_strict({{"enable_tower_interface_features", "1"}, {"nozzle_temperature_range_high", "250,250"}});
    Print print;
    Model model;
    // A brand-new Print counts one filament in use on its first apply and drops the tower; the second sees both.
    Slic3r::Test::init_print({Slic3r::Test::cube(10)}, print, model, config);
    print.apply(model, config);
    print.set_machine(Machine::from_bambu_flag(bambu));
    return Slic3r::Test::gcode(print);
}

size_t count_of(const std::vector<std::string> &cmds, const std::string &token)
{
    return size_t(std::count(cmds.begin(), cmds.end(), token));
}

} // namespace

TEST_CASE("A tower writes each firmware's own planner flush, dwell, speed override, pressure advance off and motor current",
          "[FirmwareDialect][WipeTower]")
{
    const GCodeFlavor flavor     = any_flavor();
    const std::string tower_type = GENERATE("type1", "type2");
    const bool        bambu      = GENERATE(false, true);
    const TowerCase   tower_case = GENERATE(TowerCase::Ramming, TowerCase::Monitored, TowerCase::Interface);
    CAPTURE(int(flavor), tower_type, bambu, int(tower_case));
    // A Bambu machine always prints the Type 1 tower.
    const bool type2   = tower_type == "type2" && !bambu;
    const bool klipper = flavor == gcfKlipper;
    const bool marlin  = flavor == gcfMarlinLegacy || flavor == gcfMarlinFirmware;
    const bool reprap  = flavor == gcfRepRapFirmware || flavor == gcfRepRapSprinter;

    const std::vector<std::string> cmds  = commands(tower_gcode(flavor, tower_type, bambu, tower_case));
    const std::string              flush = klipper ? "M400" : "G4 S0";

    // Klipper syncs with M400, every other flavor with a zero dwell.
    CHECK((count_of(cmds, "G4 S0") > 0) == !klipper);
    if (type2)
        CHECK((count_of(cmds, "M400") > 0) == klipper);

    // Marlin backs up and restores the speed override; no other flavor has the command.
    CHECK((count_of(cmds, "M220 B") > 0) == marlin);
    CHECK((count_of(cmds, "M220 R") > 0) == marlin);

    // The Type 1 tower never turns pressure advance off, waits or sets the motor current in these slices.
    const auto pressure_advance_off = [&cmds] {
        std::set<std::string> forms;
        for (const std::string &c : cmds) {
            if (c == "SET_PRESSURE_ADVANCE ADVANCE=0")
                forms.insert("SET_PRESSURE_ADVANCE ADVANCE=0");
            else if (c == "M900 K0")
                forms.insert("M900 K0");
            else if (c.rfind("M572 D", 0) == 0 && c.size() > 3 && c.compare(c.size() - 3, 3, " S0") == 0)
                forms.insert("M572 D<tool> S0");
        }
        return forms;
    };
    const std::string dwell_2s = klipper ? "G4 P2000" : "G4 S2.000";
    const std::string dwell_1_5s = klipper ? "G4 P1500" : "G4 S1.500";
    const std::string current    = std::string(reprap ? "M906" : "M907") + " E750";
    if (!type2) {
        CHECK(pressure_advance_off().empty());
        CHECK(count_of(cmds, dwell_2s) == 0);
        CHECK(count_of(cmds, current) == 0);
        return;
    }

    // Type 2 rams (pressure advance off), waits the filament's delay, and raises the extruder current.
    const std::string off = klipper ? "SET_PRESSURE_ADVANCE ADVANCE=0" : reprap ? "M572 D<tool> S0" : "M900 K0";
    CHECK(pressure_advance_off() == std::set<std::string>{off});
    CHECK(count_of(cmds, dwell_2s) > 0);
    if (klipper)
        CHECK(count_of(cmds, current) == 0); // Klipper sets no motor current
    else
        CHECK(count_of(cmds, current) > 0);
    CHECK(count_of(cmds, reprap ? "M907 E750" : "M906 E750") == 0);

    if (tower_case == TowerCase::Interface) {
        // The interface temperature's wait is stripped from the toolchange together with the flush before it; what
        // the toolchange adds is the cooldown to the base temperature, flushed first except on Klipper.
        const std::vector<std::string> plain = commands(tower_gcode(flavor, tower_type, bambu, TowerCase::Ramming));
        const size_t added_flushes   = count_of(cmds, flush) - count_of(plain, flush);
        const size_t added_cooldowns = count_of(cmds, "M104 S200") - count_of(plain, "M104 S200");
        REQUIRE(added_cooldowns > 0);
        CHECK(added_flushes == (klipper ? 0 : added_cooldowns));
    }
    if (tower_case == TowerCase::Monitored) {
        // The filament sensor is paused behind a planner flush, which Klipper keeps too, and the tower waits 1.5 s.
        CHECK(count_of(cmds, dwell_1_5s) > 0);
        const auto paused = std::find(cmds.begin(), cmds.end(), "M591 S0");
        REQUIRE(paused != cmds.end());
        REQUIRE(paused != cmds.begin());
        CHECK(*(paused - 1) == flush);
    }
}

TEST_CASE("A Type 1 tower's acceleration keeps its own Klipper and Repetier forms", "[FirmwareDialect][WipeTower]")
{
    const GCodeFlavor flavor         = GENERATE(gcfMarlinLegacy, gcfMarlinFirmware, gcfRepRapFirmware, gcfKlipper, gcfRepetier);
    const bool        accel_to_decel = GENERATE(false, true);
    CAPTURE(int(flavor), accel_to_decel);
    DynamicPrintConfig config = Slic3r::Test::multifilament_config(2, {
        {"sparse_infill_filament_id", 1},
        {"internal_solid_filament_id", 1},
        {"top_surface_filament_id", 1},
        {"bottom_surface_filament_id", 1},
        {"outer_wall_filament_id", 2},
        {"inner_wall_filament_id", 2},
        {"enable_prime_tower", true},
        {"wipe_tower_x", 50},
        {"wipe_tower_y", 50},
        {"layer_height", 0.3},
        {"gcode_flavor", ConfigOptionEnum<GCodeFlavor>::get_enum_names()[int(flavor)]},
        {"wipe_tower_type", "type1"},
        {"accel_to_decel_enable", accel_to_decel ? "1" : "0"},
        {"accel_to_decel_factor", "50%"},
        {"default_acceleration", "1000"},
        // Off, so that the G-code writer's travels to the tower set no acceleration of their own among the tower's.
        {"travel_acceleration", "0"},
        {"initial_layer_travel_acceleration", "0"},
        {"machine_max_acceleration_extruding", "5000"},
    });
    Print print;
    Model model;
    Slic3r::Test::init_print({Slic3r::Test::cube(10)}, print, model, config);
    print.apply(model, config);
    const std::string &start = GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Tower_Start, false);
    const std::string &end   = GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Wipe_Tower_End, false);
    const std::string  gcode = Slic3r::Test::gcode(print);
    std::string        tower;
    for (size_t pos = gcode.find(start); pos != std::string::npos;) {
        const size_t stop = gcode.find(end, pos);
        if (stop == std::string::npos)
            break;
        tower.append(gcode, pos, stop - pos);
        pos = gcode.find(start, stop);
    }
    const std::vector<std::string> cmds = commands(tower);
    REQUIRE_FALSE(cmds.empty());

    // The accelerations the tower sets, by the command that sets them.
    const auto with_prefix = [&cmds](const std::string &prefix) {
        std::vector<std::string> out;
        for (const std::string &c : cmds)
            if (c.rfind(prefix, 0) == 0)
                out.push_back(c);
        return out;
    };
    const std::vector<std::string> limits = with_prefix("SET_VELOCITY_LIMIT");
    const std::vector<std::string> m201   = with_prefix("M201 ");
    const std::vector<std::string> m202   = with_prefix("M202 ");
    const std::vector<std::string> m204   = with_prefix("M204 ");
    if (flavor == gcfKlipper && accel_to_decel) {
        // One line, so Klipper derives the limit from this acceleration.
        REQUIRE_FALSE(limits.empty());
        for (const std::string &c : limits) {
            CHECK_THAT(c, ContainsSubstring(" ACCEL_TO_DECEL="));
            CHECK_THAT(c, ContainsSubstring(" MINIMUM_CRUISE_RATIO=0.5"));
        }
        CHECK(m204.empty());
    } else if (flavor == gcfKlipper) {
        // Without accel_to_decel the tower writes M204 S, not SET_VELOCITY_LIMIT.
        CHECK(limits.empty());
        REQUIRE_FALSE(m204.empty());
        for (const std::string &c : m204)
            CHECK_THAT(c, StartsWith("M204 S"));
    } else if (flavor == gcfRepetier) {
        // The print and the travel acceleration, both set to the same value.
        REQUIRE_FALSE(m201.empty());
        REQUIRE(m201.size() == m202.size());
        for (size_t i = 0; i < m201.size(); ++i)
            CHECK(m201[i].substr(5) == m202[i].substr(5));
        CHECK(m204.empty());
    } else {
        REQUIRE_FALSE(m204.empty());
        const std::string prefix = flavor == gcfMarlinLegacy ? "M204 S" : "M204 P";
        for (const std::string &c : m204)
            CHECK_THAT(c, StartsWith(prefix));
    }
}

// The slices above reach the tower commands for tools 0 and 1 and a 1.5 s and a 2 s wait; these are the values
// they never reach, pinned on the dialect the towers ask.
TEST_CASE("The dialect spells the tower's pressure advance off for any tool and its dwell for any length", "[FirmwareDialect][WipeTower]")
{
    const GCodeFlavor flavor = any_flavor();
    CAPTURE(int(flavor));
    const FirmwareDialect &dialect = firmware_dialect(flavor);
    const bool             reprap  = flavor == gcfRepRapFirmware || flavor == gcfRepRapSprinter;

    CHECK(dialect.disable_pressure_advance(2) == (flavor == gcfKlipper ? "SET_PRESSURE_ADVANCE ADVANCE=0" : reprap ? "M572 D2 S0" : "M900 K0"));
    CHECK(dialect.dwell(0.25f) == (flavor == gcfKlipper ? "G4 P250" : "G4 S0.250"));
    CHECK(dialect.set_extruder_motor_current(550) == (flavor == gcfKlipper ? "" : reprap ? "M906 E550" : "M907 E550"));
}
