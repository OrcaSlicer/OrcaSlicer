#include <catch2/catch_all.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Extruder.hpp"
#include "libslic3r/GCodeWriter.hpp"
#include <sstream>
#include <string>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/calib.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Point.hpp"

using namespace Slic3r;

namespace {

// The width-resolution getters are protected; expose them so the resolution can be asserted directly.
struct PaPatternProbe : public CalibPressureAdvancePattern
{
    using CalibPressureAdvancePattern::CalibPressureAdvancePattern;
    using CalibPressureAdvancePattern::line_width;
    using CalibPressureAdvancePattern::line_width_first_layer;
};

} // namespace

TEST_CASE("Zero calibration line width resolves to a positive default", "[Calib][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"line_width", "0"},
        {"initial_layer_line_width", "0"},
    });

    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();

    Calib_Params params;
    params.mode = CalibMode::Calib_PA_Pattern;

    PaPatternProbe pattern(params, config, /* is_bbl_machine */ true, *model.objects.front(), Vec3d(0, 0, 0));

    REQUIRE(pattern.line_width() > 0.);
    REQUIRE(pattern.line_width_first_layer() > 0.);
}

namespace {

struct EndState { double final_e; double max_e; };

EndState simulate_absolute_e(const std::string &gcode)
{
    double final_e = 0.;
    double max_e   = 0.;

    std::istringstream lines(gcode);
    std::string        line;
    while (std::getline(lines, line)) {
        std::istringstream words(line);
        std::string        op;
        if (!(words >> op))
            continue;
        if (op != "G1" && op != "G0" && op != "G92")
            continue;

        std::string word;
        while (words >> word) {
            if (word.size() >= 2 && word[0] == 'E') {
                final_e = std::stod(word.substr(1));
                max_e   = std::max(max_e, final_e);
                break;
            }
        }
    }

    return {final_e, max_e};
}

} // namespace

TEST_CASE("PA pattern resets the extruder after the final layer in absolute E mode", "[Calib][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"use_relative_e_distances", "0"},
        {"line_width", "0.45"},
        {"initial_layer_line_width", "0.45"},
    });

    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();

    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Pattern;
    params.start = 0.;
    params.end   = 0.08;
    params.step  = 0.002;

    CalibPressureAdvancePattern pattern(params, config, /* is_bbl_machine */ false, *model.objects.front(), Vec3d(0, 0, 0));
    const CustomGCode::Info     info = pattern.generate_custom_gcodes(config, /* is_bbl_machine */ false, *model.objects.front(),
                                                                      Vec3d(0, 0, 0));

    std::string gcode;
    for (const CustomGCode::Item &item : info.gcodes)
        gcode += item.extra;

    const EndState state = simulate_absolute_e(gcode);

    REQUIRE(state.max_e > 1.);
    REQUIRE_THAT(state.final_e, Catch::Matchers::WithinAbs(0., 1e-9));
}

TEST_CASE("a temperature tower's temperatures are brought into 155-500 and rounded down to 5 degree blocks", "[Calib]")
{
    using Catch::Matchers::WithinAbs;
    CHECK_THAT(clamp_calib_temp(154.), WithinAbs(155., 1e-9));
    CHECK_THAT(clamp_calib_temp(155.), WithinAbs(155., 1e-9));
    CHECK_THAT(clamp_calib_temp(230.), WithinAbs(230., 1e-9));
    CHECK_THAT(clamp_calib_temp(500.), WithinAbs(500., 1e-9));
    CHECK_THAT(clamp_calib_temp(501.), WithinAbs(500., 1e-9));

    CHECK_THAT(round_calib_temp(232.), WithinAbs(230., 1e-9));
    CHECK_THAT(round_calib_temp(234.9), WithinAbs(230., 1e-9));
    CHECK_THAT(round_calib_temp(235.), WithinAbs(235., 1e-9));
    CHECK_THAT(round_calib_temp(clamp_calib_temp(999.)), WithinAbs(500., 1e-9));
    CHECK_THAT(round_calib_temp(clamp_calib_temp(1.)), WithinAbs(155., 1e-9));
}

namespace {

// Filament fed per mm over all extruding moves of a PA pattern printed with `filament_id`, in relative E mode.
double pa_pattern_e_per_mm(const DynamicPrintConfig &config, int filament_id)
{
    Model model;
    model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();

    Calib_Params params;
    params.mode        = CalibMode::Calib_PA_Pattern;
    params.start       = 0.;
    params.end         = 0.02;
    params.step        = 0.002;
    params.filament_id = filament_id;

    CalibPressureAdvancePattern pattern(params, config, /* is_bbl_machine */ false, *model.objects.front(), Vec3d(0, 0, 0));
    const CustomGCode::Info     info = pattern.generate_custom_gcodes(config, /* is_bbl_machine */ false, *model.objects.front(),
                                                                      Vec3d(0, 0, 0));

    double x = 0., y = 0., e = 0., length = 0.;
    for (const CustomGCode::Item &item : info.gcodes) {
        std::istringstream lines(item.extra);
        std::string        line;
        while (std::getline(lines, line)) {
            std::istringstream words(line);
            std::string        op;
            if (!(words >> op) || (op != "G0" && op != "G1"))
                continue;
            double      nx = x, ny = y, de = 0.;
            std::string word;
            while (words >> word && word[0] != ';') {
                if (word[0] == 'X')
                    nx = std::stod(word.substr(1));
                else if (word[0] == 'Y')
                    ny = std::stod(word.substr(1));
                else if (word[0] == 'E')
                    de = std::stod(word.substr(1));
            }
            const double dist = std::hypot(nx - x, ny - y);
            if (de > 0. && dist > 0.) {
                e += de;
                length += dist;
            }
            x = nx;
            y = ny;
        }
    }
    return length > 0. ? e / length : 0.;
}

} // namespace

TEST_CASE("PA pattern extrudes with the diameter and flow ratio of its test filament", "[Calib]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"use_relative_e_distances", "1"},
        {"line_width", "0.45"},
        {"initial_layer_line_width", "0.45"},
        {"filament_diameter", "1.75,2.85"},
        {"filament_flow_ratio", "1,0.9"},
    });

    const double first  = pa_pattern_e_per_mm(config, 0);
    const double second = pa_pattern_e_per_mm(config, 1);
    REQUIRE(first > 0.);
    // Same lines, so the feed scales with the flow ratio over the filament cross-section.
    const double expected = (1.75 * 1.75) / (2.85 * 2.85) * 0.9;
    REQUIRE_THAT(second / first, Catch::Matchers::WithinRel(expected, 0.005));
}

TEST_CASE("A pressure advance pattern writes the tags of the machine it is made for", "[Calib][Machine]")
{
    const auto pattern_gcode = [](bool is_bbl_machine) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        Model              model;
        model.add_object("cube", "", make_cube(20, 20, 20))->add_instance();
        Calib_Params params;
        params.mode  = CalibMode::Calib_PA_Pattern;
        params.start = 0.;
        params.end   = 0.02;
        params.step  = 0.002;
        CalibPressureAdvancePattern pattern(params, config, is_bbl_machine, *model.objects.front(), Vec3d(0, 0, 0));
        std::string gcode;
        for (const CustomGCode::Item &item : pattern.generate_custom_gcodes(config, is_bbl_machine, *model.objects.front(), Vec3d(0, 0, 0)).gcodes)
            gcode += item.extra;
        return gcode;
    };
    const std::string generic = pattern_gcode(false);
    CHECK(generic.find(";TYPE:") != std::string::npos);
    CHECK(generic.find("; FEATURE: ") == std::string::npos);
    const std::string bambu = pattern_gcode(true);
    CHECK(bambu.find("; FEATURE: ") != std::string::npos);
    CHECK(bambu.find(";TYPE:") == std::string::npos);
}

TEST_CASE("PA pattern synchronization preserves live filament and retraction accounting", "[Calib][Regression]")
{
    const bool shared = GENERATE(false, true);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"gcode_flavor", "klipper"},
        {"use_relative_e_distances", "0"},
        {"single_extruder_multi_material", shared ? "1" : "0"},
        {"retraction_length", "5"},
        {"retract_restart_extra", "0.1"},
        {"line_width", "0.45"},
        {"initial_layer_line_width", "0.56"},
    });
    Model model;
    model.add_object("handle", "", make_cube(5., 5., 0.8))->add_instance();
    Calib_Params params;
    params.mode = CalibMode::Calib_PA_Pattern;
    CalibPressureAdvancePattern pattern(params, config, false, *model.objects.front(), Vec3d::Zero());
    const auto generated = pattern.generate_custom_gcodes(config, false, *model.objects.front(), Vec3d::Zero());
    REQUIRE(generated.gcodes.size() == 4);
    const std::string &block = generated.gcodes[1].extra;

    PrintConfig print_config;
    print_config.apply(config, true);
    GCodeWriter writer;
    writer.apply_print_config(print_config);
    writer.set_extruders({0});
    writer.set_extruder(0);
    writer.extrude_to_xy(Vec2d(10., 10.), 10.);
    writer.retract();
    const Extruder &filament = *writer.filament();
    REQUIRE_THAT(filament.E(), Catch::Matchers::WithinAbs(5., 1e-9));
    REQUIRE_THAT(writer.get_extruder_retracted_length(0), Catch::Matchers::WithinAbs(5., 1e-9));
    REQUIRE_THAT(filament.restart_extra(), Catch::Matchers::WithinAbs(0.1, 1e-9));
    const double used = filament.used_filament();
    const double volume = filament.extruded_volume();

    // An incomplete second block or a coordinate-changing command outside a
    // genuine block must leave the entire item and the live state untouched.
    const std::string invalid = block + "; start pressure advance pattern for layer\n";
    CHECK(CalibPressureAdvancePattern::synchronized_gcode(writer, invalid) == invalid);
    CHECK_THAT(filament.E(), Catch::Matchers::WithinAbs(5., 1e-9));
    CHECK_THAT(writer.get_extruder_retracted_length(0), Catch::Matchers::WithinAbs(5., 1e-9));
    CHECK_THAT(filament.used_filament(), Catch::Matchers::WithinAbs(used, 1e-9));

    CHECK(CalibPressureAdvancePattern::synchronized_gcode(writer, block) != block);
    CHECK_THAT(filament.E(), Catch::Matchers::WithinAbs(0., 1e-9));
    CHECK_THAT(writer.get_extruder_retracted_length(0), Catch::Matchers::WithinAbs(5., 1e-9));
    CHECK_THAT(filament.restart_extra(), Catch::Matchers::WithinAbs(0.1, 1e-9));
    CHECK_THAT(filament.used_filament(), Catch::Matchers::WithinAbs(used, 1e-9));
    CHECK_THAT(filament.extruded_volume(), Catch::Matchers::WithinAbs(volume, 1e-9));
    writer.unretract();
    CHECK_THAT(filament.E(), Catch::Matchers::WithinAbs(5.1, 1e-9));
}

TEST_CASE("PA pattern synchronization requires independent zero-based blocks", "[Calib][Regression]")
{
    const std::string begin = "; start pressure advance pattern for layer\n", end = "; end pressure advance pattern for layer\n";
    const std::string role = ";TYPE:Outer wall\n", pa = "M900 K0.07; Override pressure advance value\n";
    const std::string origin = "G1 E-5\nG1 E0\n", moves = "G1 X10 Y0 E1\nG1 X20 Y0 E2\n", reset = "G92 E0\n";
    const std::string body = origin + role + pa + moves + reset;
    const std::string valid = begin + body + end;
    const std::string continuous = begin + role + pa + "G1 X10 Y0 E201\nG1 X20 Y0 E202\n" + end;
    const std::string late_reset = begin + role + pa + "G1 X10 Y0 E201\n" + reset + "G1 X20 Y0 E202\n" + end;
    const std::string terminal_reset = begin + role + pa + "G1 X10 Y0 E201\nG1 X20 Y0 E202\n" + reset + end;
    const std::string roleless_terminal = begin + pa + pa + pa + "G1 X10 Y0 E201\nG1 X20 Y0 E202\n" + reset + end;
    const std::string roleless_continuous = begin + pa + pa + pa + "G1 E195\nG1 E200\n" + moves + reset + end;
    const std::string positioning = "G1 X0 Y0\n";

    PrintConfig config;
    config.use_relative_e_distances.value = false;
    const double live_retraction = GENERATE(5., 0.8, 0.);
    config.retraction_length.values = {live_retraction};
    GCodeWriter writer;
    writer.apply_print_config(config);
    writer.set_extruders({0});
    writer.set_extruder(0);
    const auto changed = [&](const std::string &text) {
        writer.extrude_to_xy(Vec2d(1., 1.), 7.);
        const double before = writer.filament()->E();
        const bool result = CalibPressureAdvancePattern::synchronized_gcode(writer, text) != text;
        CHECK_THAT(writer.filament()->E(), Catch::Matchers::WithinAbs(result ? 0. : before, 1e-9));
        return result;
    };

    CHECK(changed(valid));
    CHECK(changed("M117 Note\n" + valid + "M117 Between\n" + valid));
    CHECK(changed("M82\nG90\nG92 E0\n" + valid + "G92 E0\n"));
    CHECK(changed(begin + positioning + role + pa + moves + reset + end)); // generated without software retraction
    CHECK(changed(begin + reset + role + pa + moves + reset + end)); // explicit entry reset
    // Roleless historical blocks must match the configured retract length.
    CHECK(changed(begin + origin + pa + moves + pa + pa + reset + end) == (live_retraction == 5.));
    CHECK_FALSE(changed(continuous));
    CHECK_FALSE(changed(valid + continuous));
    CHECK_FALSE(changed(continuous + continuous));
    CHECK_FALSE(changed(late_reset));
    CHECK_FALSE(changed(terminal_reset));
    CHECK_FALSE(changed(roleless_terminal));
    CHECK_FALSE(changed(begin + positioning + role + pa + "G1 X10 Y0 E201\nG1 X20 Y0 E202\n" + reset + end));
    CHECK_FALSE(changed(begin + positioning + pa + pa + pa + "G1 X10 Y0 E201\nG1 X20 Y0 E202\n" + reset + end));
    // An inserted mid-block reset must not inflate the later extrusion reference.
    CHECK_FALSE(changed(begin + positioning + role + pa + "G1 X10 Y0 E201\n" + reset + "G1 X20 Y0 E202\nG1 X30 Y0 E203\n" + reset + end));
    CHECK_FALSE(changed(roleless_continuous));
    // A first software retract ending above E0 can inherit a positive E coordinate.
    CHECK_FALSE(changed(begin + "G1 E195\nG1 E200\n" + role + pa + "G1 X10 Y0 E201\nG1 X20 Y0 E202\n" + reset + end));
    CHECK_FALSE(changed(begin + origin + role + pa + moves + end)); // resetless final layer
    CHECK_FALSE(changed(begin + body + "G1 X30 Y0 E3\n" + end)); // extrusion after the last reset

    // Every malformed variant otherwise has the necessary evidence of a
    // generated zero-based pattern and an E0 exit reset.
    for (const std::string &malformed : {begin + valid, valid + begin, valid + end, begin + body, body + end,
            begin + origin + role + moves + reset + end,
            begin + origin + pa + moves + reset + end,
            begin + origin + role + pa + "G1 X10 E1\n" + reset + end,
            "M83\n" + valid, "G91\n" + valid, "T1\n" + valid,
            valid + "G1 E2\n", valid + "G92 E2\n", valid + "G92 X2 E0\n",
            "G10\n" + valid, valid + "G11\n", "G22\n" + valid, valid + "G23\n"}) {
        CAPTURE(malformed);
        CHECK_FALSE(changed(malformed));
    }
    const std::string unrelated = begin + origin + pa + moves + reset + end;
    CHECK_FALSE(changed("M117 Custom message\n" + unrelated));
    CHECK_FALSE(changed(unrelated + "M117 Custom message\n"));
    CHECK_FALSE(changed(begin + "M117 Custom message\n" + end));
    CHECK_FALSE(changed(begin + origin + pa + "G1 X10 E1 ; Print pattern wall\n" + reset + end));
    CHECK_FALSE(changed(begin + origin + pa + moves + pa + reset + end));
    CHECK_FALSE(changed("; start pressure advance pattern for layer (notes)\n" + body + end));
}
