#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"
#include "test_helpers.hpp"

using namespace Slic3r;

namespace {

struct Move
{
    double feedrate; // mm/min
    double e_per_mm;
};

// Extruding moves under a ";TYPE:<type>" tag: only the first one after each tag, or all of them. The PA line test prints
// no object, so its fast segments are the first move after each ";TYPE:Outer wall" and the box under its numbers is
// all of ";TYPE:Bottom surface".
std::vector<Move> extrusions_of_type(const std::string &gcode, const std::string &type, bool first_only)
{
    const std::string  tag = ";TYPE:" + type;
    std::vector<Move>  out;
    std::istringstream lines(gcode);
    std::string        line;
    bool               relative = false;
    bool               armed    = false;
    double             x = 0., y = 0., e = 0., f = 0.;
    while (std::getline(lines, line)) {
        if (line.rfind(";TYPE:", 0) == 0) {
            armed = line == tag;
            continue;
        }
        if (line.rfind("M83", 0) == 0)
            relative = true;
        else if (line.rfind("M82", 0) == 0)
            relative = false;
        const bool is_move = line.rfind("G1 ", 0) == 0 || line.rfind("G0 ", 0) == 0;
        if (!is_move && line.rfind("G92 ", 0) != 0)
            continue;

        std::istringstream words(line.substr(0, line.find(';')));
        std::string        word;
        words >> word; // the command
        double nx = x, ny = y, ev = 0.;
        bool   has_e = false;
        while (words >> word) {
            const double v = std::stod(word.substr(1));
            switch (word[0]) {
            case 'X': nx = v; break;
            case 'Y': ny = v; break;
            case 'E': ev = v; has_e = true; break;
            case 'F': f = v; break;
            default: break;
            }
        }
        if (!is_move) { // G92
            if (has_e)
                e = ev;
            continue;
        }
        const double length = std::hypot(nx - x, ny - y);
        if (has_e && armed && length > 0.) {
            out.push_back({f, (relative ? ev : ev - e) / length});
            armed = !first_only;
        }
        if (has_e)
            e = relative ? e + ev : ev;
        x = nx;
        y = ny;
    }
    return out;
}

DynamicPrintConfig klipper_pattern_config(double acceleration, int machine_limit)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"gcode_flavor", "klipper"},
        {"default_acceleration", 0},
        {"inner_wall_acceleration", 0},
        {"outer_wall_acceleration", acceleration},
        {"emit_machine_limits_to_gcode", false},
        {"machine_max_acceleration_x", machine_limit},
        {"machine_max_acceleration_y", machine_limit},
        {"machine_max_acceleration_extruding", machine_limit},
    });
    return config;
}

void check_pattern_acceleration(const std::string &layer, int expected)
{
    const std::string command = "SET_VELOCITY_LIMIT ACCEL=";
    const auto        last    = layer.rfind(command);
    if (expected == 0) {
        CHECK(last == std::string::npos);
        CHECK(layer.find("M204 ") == std::string::npos);
    } else {
        REQUIRE(last != std::string::npos);
        CHECK(std::stoi(layer.substr(last + command.size())) == expected);
    }
}

struct RetractionStep
{
    double z;
    double length;
};

// The length the retraction tower records at each layer, from its per-layer comment.
std::vector<RetractionStep> retraction_tower_steps(const std::string &gcode)
{
    static const std::regex     pattern(R"(^; Calib_Retraction_tower: Z_HEIGHT: ([^,]+), length:(.+)$)");
    std::vector<RetractionStep> steps;
    std::istringstream          lines(gcode);
    for (std::string line; std::getline(lines, line);) {
        std::smatch match;
        if (std::regex_search(line, match, pattern))
            steps.push_back({std::stod(match[1].str()), std::stod(match[2].str())});
    }
    return steps;
}

// The calibration's per-layer commands live after the first layer-change tag, away from the start and end G-code.
std::string after_first_layer_change(const std::string &gcode)
{
    const size_t begin = gcode.find(";LAYER_CHANGE");
    return begin == std::string::npos ? std::string() : gcode.substr(begin);
}

// The first capture group's numeric value from every line matching `pattern` after the first layer change.
std::vector<double> values_after_first_layer(const std::string &gcode, const std::regex &pattern)
{
    std::vector<double> values;
    std::istringstream  lines(after_first_layer_change(gcode));
    for (std::string line; std::getline(lines, line);) {
        std::smatch match;
        if (std::regex_search(line, match, pattern))
            values.push_back(std::stod(match[1].str()));
    }
    return values;
}

struct LayerTemperature
{
    std::string code;
    int         value;
};

// Nozzle-temperature commands the temperature tower emits after the first layer change.
std::vector<LayerTemperature> layer_temperature_commands(const std::string &gcode)
{
    static const std::regex       pattern(R"(^(M104|M109|G10) S([0-9]+))");
    std::vector<LayerTemperature> commands;
    std::istringstream            lines(after_first_layer_change(gcode));
    for (std::string line; std::getline(lines, line);) {
        std::smatch match;
        if (std::regex_search(line, match, pattern))
            commands.push_back({match[1].str(), std::stoi(match[2].str())});
    }
    return commands;
}

std::regex pressure_advance_pattern(const std::string &flavor)
{
    if (flavor == "marlin2")
        return std::regex(R"(^M900 K([0-9.]+))");
    if (flavor == "klipper")
        return std::regex(R"(^SET_PRESSURE_ADVANCE ADVANCE=([0-9.]+))");
    if (flavor == "reprapfirmware")
        return std::regex(R"(^M572 D0 S([0-9.]+))");
    return std::regex(R"(^M233 X([0-9.]+) Y[0-9.]+)");
}

std::regex cornering_pattern(const std::string &variant)
{
    if (variant == "marlin2-jd")
        return std::regex(R"(^M205 J([0-9.]+))");
    if (variant == "klipper")
        return std::regex(R"(^SET_VELOCITY_LIMIT SQUARE_CORNER_VELOCITY=([0-9.]+))");
    if (variant == "repetier")
        return std::regex(R"(^M207 X([0-9.]+))");
    return std::regex(R"(^M205 X([0-9.]+) Y[0-9.]+)");
}

} // namespace

TEST_CASE("The PA pattern respects the requested Klipper acceleration", "[Calib][Regression]")
{
    // The writer takes whole mm/s², so 0.5 also leaves acceleration to the firmware.
    const double acceleration = GENERATE(0., 0.5, 1500.);
    CAPTURE(acceleration);
    const auto         config = klipper_pattern_config(acceleration, 3000);
    const Model        model  = Test::model("pattern", Test::cube(20));
    const ModelObject &object = *model.objects.front();
    const Vec3d        origin(0., 0., 0.);
    const Calib_Params params = calib_default_params(CalibMode::Calib_PA_Pattern, config);
    CalibPressureAdvancePattern pattern(params, config, false, object, origin);
    const auto info = pattern.generate_custom_gcodes(config, false, object, origin);

    REQUIRE(info.gcodes.size() > 1);
    for (size_t i = 0; i < info.gcodes.size(); ++i) {
        CAPTURE(i);
        const std::string &layer = info.gcodes[i].extra;
        REQUIRE(layer.find("SET_PRESSURE_ADVANCE ") != std::string::npos);
        if (i > 0 || acceleration < 1.)
            check_pattern_acceleration(layer, int(acceleration));
    }
}

TEST_CASE("Regenerating a PA pattern reissues the machine-limited acceleration", "[Calib][Regression]")
{
    // The temporary 1499 and requested 1500 both clamp to the same value.
    constexpr int limit = 1000;
    constexpr std::array<int, 4> requests = {1500, 0, 1500, 1500};

    auto               config = klipper_pattern_config(requests[0], limit);
    const Model        model  = Test::model("pattern", Test::cube(20));
    const ModelObject &object = *model.objects.front();
    const Vec3d        origin(0., 0., 0.);
    const Calib_Params params = calib_default_params(CalibMode::Calib_PA_Pattern, config);
    CalibPressureAdvancePattern pattern(params, config, false, object, origin);

    for (size_t i = 0; i < requests.size(); ++i) {
        CAPTURE(i, requests[i]);
        config.opt_float("outer_wall_acceleration", 0) = requests[i];
        const auto info = pattern.generate_custom_gcodes(config, false, object, origin);
        REQUIRE(info.gcodes.size() > 1);
        for (size_t layer = 1; layer < info.gcodes.size(); ++layer) {
            CAPTURE(layer);
            check_pattern_acceleration(info.gcodes[layer].extra, std::min(requests[i], limit));
        }
    }
}

TEST_CASE("The PA line test prints with the speed and extrusion of the filament assigned to it", "[Calib]")
{
    // Filament 1: 1.75 mm, flow ratio 1, up to 21 mm3/s. Filament 2: 2.85 mm, flow ratio 0.9, up to 4 mm3/s, so its
    // volumetric limit caps the fast lines well below filament 1's.
    const int  filament      = GENERATE(1, 2);
    const bool print_numbers = GENERATE(false, true);
    CAPTURE(filament, print_numbers);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"filament_self_index", "1,2"},
        {"filament_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"filament_diameter", "1.75,2.85"},
        {"filament_flow_ratio", "1,0.9"},
        {"filament_max_volumetric_speed", "21,4"},
        {"print_flow_ratio", "1"},
        {"outer_wall_speed", "200"},
        {"initial_layer_print_height", "0.2"},
        {"enable_prime_tower", 0},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
    });
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", std::to_string(filament)}}};
    Test::init_print({Test::cube(20)}, print, model, config, &overrides);
    Calib_Params params;
    params.mode          = CalibMode::Calib_PA_Line;
    params.start         = 0.;
    params.end           = 0.02;
    params.step          = 0.002;
    params.print_numbers = print_numbers;
    print.set_calib_params(params);
    const std::string       gcode    = Test::gcode(print);
    const std::vector<Move> segments = extrusions_of_type(gcode, "Outer wall", true);
    REQUIRE_FALSE(segments.empty());
    // The box under the numbers is drawn with the same line width and height as the PA lines.
    const std::vector<Move> box = extrusions_of_type(gcode, "Bottom surface", false);
    CHECK(box.empty() != print_numbers);

    // The test prints 1.5 nozzle-wide lines on the 0.2 mm first layer (CalibPressureAdvanceLine).
    const size_t idx          = size_t(filament - 1);
    const double mm3_per_mm   = Flow(0.4 * 1.5, 0.2, 0.4).mm3_per_mm();
    const double max_vol      = config.option<ConfigOptionFloats>("filament_max_volumetric_speed")->get_at(idx);
    const double diameter     = config.option<ConfigOptionFloats>("filament_diameter")->get_at(idx);
    const double flow_ratio   = config.option<ConfigOptionFloatsNullable>("filament_flow_ratio")->get_at(idx);
    // Fast lines run at the outer wall speed (at least 100 mm/s), capped by the filament's volumetric speed.
    const double fast_speed   = std::floor(std::min(std::max(100., 200.), max_vol / mm3_per_mm));
    const double e_per_mm     = mm3_per_mm * flow_ratio / (PI * diameter * diameter / 4.);
    for (const Move &move : segments) {
        CHECK_THAT(move.feedrate, Catch::Matchers::WithinAbs(fast_speed * 60., 1.));
        CHECK_THAT(move.e_per_mm, Catch::Matchers::WithinRel(e_per_mm, 0.005));
    }
    for (const Move &move : box)
        CHECK_THAT(move.e_per_mm, Catch::Matchers::WithinRel(e_per_mm, 0.005));
}

TEST_CASE("The retraction tower starts at the configured length and steps it by the configured step", "[Calib]")
{
    DynamicPrintConfig config = Test::multifilament_config(1, {
        {"initial_layer_print_height", "0.2"},
        {"layer_height", "0.2"},
        {"enable_prime_tower", 0},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
        {"belt_printer", 0},
        {"use_firmware_retraction", 0},
    });
    Print print;
    Model model;
    // A 10 mm cube at 0.2 mm layers is 50 layers, enough to step through every retraction band above the 0.4 mm offset.
    Test::init_print({Test::cube(10)}, print, model, config);
    Calib_Params params;
    params.mode  = CalibMode::Calib_Retraction_tower;
    params.start = 0.25;
    params.end   = 2.5;
    params.step  = 0.25;
    print.set_calib_params(params);

    const std::string gcode = Test::gcode(print);
    const std::vector<RetractionStep> steps = retraction_tower_steps(gcode);
    REQUIRE(steps.size() > 2u);
    // The first layer sits below the tower's height offset, so it prints at the start length.
    CHECK_THAT(steps.front().length, Catch::Matchers::WithinAbs(params.start, 1e-9));
    CHECK(steps.back().length > steps.front().length);

    std::set<int> bands;
    for (size_t i = 0; i < steps.size(); ++i) {
        if (i > 0) {
            CHECK(steps[i].z > steps[i - 1].z);
            CHECK(steps[i].length >= steps[i - 1].length - 1e-9);
        }
        // Every recorded length lies on the start + k * step ladder.
        const double band = (steps[i].length - params.start) / params.step;
        CHECK(band >= -1e-9);
        CHECK_THAT(band, Catch::Matchers::WithinAbs(std::round(band), 1e-9));
        bands.insert(static_cast<int>(std::lround(band)));
    }
    CHECK(bands.count(0) == 1u);
    // The tower steps through every band between its lowest and highest, without skipping one.
    for (int band = *bands.begin(); band <= *bands.rbegin(); ++band)
        CHECK(bands.count(band) == 1u);
}

TEST_CASE("The pressure advance tower emits the firmware's advance command from the start to the end value", "[Calib]")
{
    const std::string flavor = GENERATE(std::string("marlin2"), std::string("klipper"), std::string("reprapfirmware"),
                                        std::string("repetier"));
    CAPTURE(flavor);
    DynamicPrintConfig config = Test::multifilament_config(1, {
        {"gcode_flavor", flavor},
        {"enable_pressure_advance", "0"},
        {"initial_layer_print_height", "0.2"},
        {"layer_height", "0.2"},
        {"enable_prime_tower", 0},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
        {"belt_printer", 0},
        {"machine_end_gcode", ""},
    });
    Print print;
    Model model;
    // A 10 mm cube at 0.2 mm layers is 50 layers, enough to reach every pressure advance band.
    Test::init_print({Test::cube(10)}, print, model, config);
    Calib_Params params;
    params.mode  = CalibMode::Calib_PA_Tower;
    params.start = 0.;
    params.end   = 0.02;
    params.step  = 0.002;
    print.set_calib_params(params);

    const std::vector<double> values = values_after_first_layer(Test::gcode(print), pressure_advance_pattern(flavor));
    REQUIRE(values.size() > 2u);
    CHECK_THAT(values.front(), Catch::Matchers::WithinAbs(params.start, 1e-6));
    CHECK_THAT(values.back(), Catch::Matchers::WithinAbs(params.end, 1e-6));
    for (size_t i = 1; i < values.size(); ++i)
        CHECK(values[i] >= values[i - 1] - 1e-6);
}

TEST_CASE("The temperature tower sets each layer's temperature with the firmware's non-blocking command", "[Calib]")
{
    const std::string flavor = GENERATE(std::string("marlin2"), std::string("klipper"), std::string("reprapfirmware"));
    CAPTURE(flavor);
    DynamicPrintConfig config = Test::multifilament_config(1, {
        {"gcode_flavor", flavor},
        // Same first-layer and later temperature, so the second-layer transition emits no extra command.
        {"nozzle_temperature_initial_layer", "230"},
        {"nozzle_temperature", "230"},
        {"initial_layer_print_height", "0.2"},
        {"layer_height", "0.2"},
        {"enable_prime_tower", 0},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
        {"belt_printer", 0},
        // Keep the end G-code's heater-off M104 S0 out of the per-layer temperature commands.
        {"machine_end_gcode", ""},
    });
    Print print;
    Model model;
    // A 10 mm cube at 0.2 mm layers is 50 layers, enough to reach every 5 degree band.
    Test::init_print({Test::cube(10)}, print, model, config);
    Calib_Params params;
    params.mode  = CalibMode::Calib_Temp_Tower;
    params.start = 230;
    params.end   = 190;
    params.step  = 5;
    print.set_calib_params(params);

    const std::vector<LayerTemperature> commands = layer_temperature_commands(Test::gcode(print));
    REQUIRE(commands.size() > 2u);
    // RepRapFirmware deprecates M104 for G10; the tower must not block with M109 on any flavor.
    const std::string expected_code = flavor == "reprapfirmware" ? "G10" : "M104";
    std::set<std::string> codes;
    for (const LayerTemperature &command : commands)
        codes.insert(command.code);
    CHECK(codes == std::set<std::string>{expected_code});
    CHECK(commands.front().value == static_cast<int>(params.start));
    CHECK(commands.back().value == static_cast<int>(params.end));
    for (size_t i = 1; i < commands.size(); ++i)
        CHECK(commands[i].value <= commands[i - 1].value);
}

TEST_CASE("The temperature tower respects custom temperature steps", "[Calib]")
{
    DynamicPrintConfig config = Test::multifilament_config(1, {
        {"gcode_flavor", "klipper"},
        {"initial_layer_print_height", "0.2"},
        {"layer_height", "0.2"},
        {"enable_prime_tower", 0},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
        {"belt_printer", 0},
        {"machine_end_gcode", ""},
    });
    Print print;
    Model model;
    // 40 layers at 0.2 mm: 4 bands of 10 layers each for 232 -> 220 with step 4.
    Test::init_print({Test::cube(8)}, print, model, config);
    Calib_Params params;
    params.mode  = CalibMode::Calib_Temp_Tower;
    params.start = 232;
    params.end   = 220;
    params.step  = 4;
    print.set_calib_params(params);

    const std::vector<LayerTemperature> commands = layer_temperature_commands(Test::gcode(print));
    std::vector<int>                    distinct;
    for (const LayerTemperature &command : commands)
        if (distinct.empty() || distinct.back() != command.value)
            distinct.push_back(command.value);
    CHECK(distinct == std::vector<int>{232, 228, 224, 220});

    // Non-divisible range (230 -> 190, step 15): floor to 3 blocks stopping at 200 rather than overshooting to 185.
    params.start = 230;
    params.end   = 190;
    params.step  = 15;
    print.set_calib_params(params);

    const std::vector<LayerTemperature> floored_commands = layer_temperature_commands(Test::gcode(print));
    std::vector<int>                    floored_distinct;
    for (const LayerTemperature &command : floored_commands)
        if (floored_distinct.empty() || floored_distinct.back() != command.value)
            floored_distinct.push_back(command.value);
    CHECK(floored_distinct == std::vector<int>{230, 215, 200});
}

TEST_CASE("The cornering test adjusts junction deviation on Marlin 2 when configured and jerk otherwise", "[Calib]")
{
    const std::string variant = GENERATE(std::string("marlin2-jd"), std::string("marlin2-jerk"), std::string("klipper"),
                                         std::string("repetier"));
    CAPTURE(variant);
    const std::string flavor       = variant.rfind("marlin2", 0) == 0 ? std::string("marlin2") : variant;
    const bool        junction_dev = variant == "marlin2-jd";
    const double      start        = junction_dev ? 0.05 : 2.;
    const double      end          = junction_dev ? 0.08 : 8.;
    DynamicPrintConfig config = Test::multifilament_config(1, {
        {"gcode_flavor", flavor},
        // Keep the ordinary print's first-layer limits out of the calibration's adjustment.
        {"default_jerk", "0"},
        {"default_junction_deviation", "0"},
        {"machine_max_jerk_x", "10"},
        {"machine_max_jerk_y", "10"},
        {"machine_max_junction_deviation", junction_dev ? "0.1" : "0"},
        {"initial_layer_print_height", "0.2"},
        {"layer_height", "0.2"},
        {"enable_prime_tower", 0},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
        {"belt_printer", 0},
        {"machine_end_gcode", ""},
    });
    Print print;
    Model model;
    // A 10 mm cube at 0.2 mm layers is 50 layers, enough for the ramp to reach its end.
    Test::init_print({Test::cube(10)}, print, model, config);
    Calib_Params params;
    params.mode  = CalibMode::Calib_Cornering;
    params.start = start;
    params.end   = end;
    params.step  = junction_dev ? 0.01 : 1.;
    print.set_calib_params(params);

    const std::string         gcode  = Test::gcode(print);
    const std::vector<double> values = values_after_first_layer(gcode, cornering_pattern(variant));
    REQUIRE(values.size() > 2u);
    // A gradual ramp rises from the start value and reaches the end of the dialed range. It is not pinned
    // to the end exactly because the interpolation is indexed from the first layer on.
    CHECK_THAT(values.front(), Catch::Matchers::WithinAbs(start, 1e-6));
    CHECK(values.back() >= end - 1e-6);
    CHECK(values.back() > values.front());
    for (size_t i = 1; i < values.size(); ++i)
        CHECK(values[i] >= values[i - 1] - 1e-6);

    // Only the chosen cornering model's command is emitted.
    const std::regex other = junction_dev ? std::regex(R"(^M205 X[0-9.]+)") : std::regex(R"(^M205 J[0-9.]+)");
    CHECK(values_after_first_layer(gcode, other).empty());
}
