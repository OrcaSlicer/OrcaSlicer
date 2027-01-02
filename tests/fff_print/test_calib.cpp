#include <catch2/catch_all.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <memory>
#include <optional>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>
#include <utility>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Format/bbs_3mf.hpp"
#include "libslic3r/Format/ProjectStrategy.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/GCodeWriter.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/Semver.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Utils.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/libslic3r.h"
#include "test_helpers.hpp"
#include "test_utils.hpp"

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

namespace {

DynamicPrintConfig pattern_print_config(bool relative, bool exclude_object, bool long_minimum_travel)
{
    const double height = 0.24;
    const double first_width = 0.56;
    const double width = 0.45;
    const double nozzle = 0.4;
    const double diameter = 1.75;
    const double retract = 5.;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"gcode_flavor", "klipper"},
        {"use_relative_e_distances", relative ? "1" : "0"},
        {"single_extruder_multi_material", "0"},
        {"gcode_comments", "1"},
        {"gcode_label_objects", "1"},
        {"exclude_object", exclude_object ? "1" : "0"},
        {"initial_layer_print_height", std::to_string(height)},
        {"layer_height", std::to_string(height)},
        {"nozzle_diameter", std::to_string(nozzle)},
        {"filament_diameter", std::to_string(diameter)},
        {"filament_flow_ratio", "1"},
        {"print_flow_ratio", "1"},
        {"wall_loops", "3"},
        {"solid_infill_direction", "315"},
        {"line_width", std::to_string(width)},
        {"initial_layer_line_width", std::to_string(first_width)},
        {"inner_wall_line_width", std::to_string(width)},
        {"outer_wall_line_width", std::to_string(width)},
        {"outer_wall_speed", "83"},
        {"initial_layer_speed", "30"},
        {"retraction_length", std::to_string(retract)},
        {"retraction_speed", "45"},
        {"deretraction_speed", "45"},
        {"retraction_minimum_travel", long_minimum_travel ? "100" : "2"},
        {"retract_restart_extra", "0"},
        // The PA Pattern wizard disables layer-change retraction to avoid the
        // separate overlapping-retraction problem between its two writers.
        {"retract_when_changing_layer", "0"},
        {"wipe", "0"},
        {"z_hop", "0"},
        {"use_firmware_retraction", "0"},
        {"enable_arc_fitting", "disabled"},
        {"brim_type", "no_brim"},
        {"skirt_loops", "0"},
        {"print_sequence", "by layer"},
        {"machine_start_gcode", ""},
        {"machine_end_gcode", ""},
        {"before_layer_change_gcode", ""},
        {"layer_change_gcode", ""},
        {"default_acceleration", "0"},
        {"outer_wall_acceleration", "0"},
        {"travel_acceleration", "0"},
        {"emit_machine_limits_to_gcode", "0"},
    });
    return config;
}


struct PatternFixture
{
    bool batch = false;
    bool reload = false;
    bool legacy = false;
    bool live = true;
    std::string edit;
    bool neutralize_unsupported = false;
    std::optional<double> retraction_after_reload;
};

struct ImportedPatternResources
{
    PlateDataPtrs plates;
    std::vector<Preset *> presets;
    ~ImportedPatternResources()
    {
        release_PlateData_list(plates);
        for (Preset *preset : presets)
            delete preset;
    }
};

constexpr size_t pattern_layers = 4;
const std::string pattern_begin = "; start pressure advance pattern for layer";
const std::string pattern_end = "; end pressure advance pattern for layer";
const std::string pattern_message = "M117 PA pattern review\n";

// Convert layer two of a real generated pattern to the continuous absolute E
// format from before #3314. Carry the final E from layer one into every target
// and remove resets and role tags that were absent in those versions.
void make_continuous_layer(CustomGCode::Info &generated, const std::string &edit)
{
    double offset = 0.;
    GCodeReader reader;
    reader.parse_buffer(generated.gcodes.front().extra, [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
        if (line.cmd_is("G1") && line.has_e())
            offset = line.precise_value(E);
    });
    REQUIRE(offset > 0.);
    std::string text;
    bool inserted_reset = false;
    reader.parse_buffer(generated.gcodes[1].extra, [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
        if (line.cmd_is("G92") || line.raw().rfind(";TYPE:", 0) == 0)
            return;
        std::string raw = line.raw();
        if (line.cmd_is("G1") && line.has_e()) {
            const auto axis = line.axis_pos('E');
            const size_t pos = size_t(axis.data() - line.raw().data()) + 1;
            raw.replace(pos, raw.find_first_of(" \t;", pos) - pos, std::to_string(offset + line.precise_value(E)));
            if (edit == "historical late reset" && !inserted_reset && (line.has_x() || line.has_y())) {
                raw += "\nG92 E0";
                inserted_reset = true;
            }
        }
        text += raw + "\n";
    });
    if (edit == "historical terminal reset" || edit == "historical zero retract terminal")
        text.insert(text.rfind(pattern_end), "G92 E0\n");
    generated.gcodes[1].extra = std::move(text);
}

void neutralize_pattern_markers(std::string &text, bool restore = false)
{
    const std::string pattern = "pressure advance pattern for layer", neutral = "ordinary custom G-code";
    const std::string &from = restore ? neutral : pattern, &to = restore ? pattern : neutral;
    for (size_t pos = text.find(from); pos != std::string::npos; pos = text.find(from, pos + to.size()))
        text.replace(pos, from.size(), to);
}

std::vector<std::string> executable_commands(const std::string &gcode)
{
    const size_t end = gcode.find("; EXECUTABLE_BLOCK_END");
    REQUIRE(end != std::string::npos);
    std::vector<std::string> commands;
    GCodeReader reader;
    reader.parse_buffer(gcode.substr(0, end), [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
        if (!line.cmd().empty())
            commands.push_back(line.raw().substr(0, line.raw().find(';')));
    });
    return commands;
}

std::string export_fixture(DynamicPrintConfig config, const PatternFixture &fixture, const std::string *custom = nullptr)
{
    const ScopedSlic3rTemporaryDir temporary_dir("orca_pa_pattern");
    const bool previous_comments = GCodeWriter::full_gcode_comment;
    const ScopeGuard restore_comments([previous_comments] { GCodeWriter::full_gcode_comment = previous_comments; });
    GCodeWriter::full_gcode_comment = config.opt_bool("gcode_comments");
    const size_t count = fixture.batch ? 2 : 1;
    Print print;
    Model model;
    std::vector<TriangleMesh> meshes;
    for (size_t i = 0; i < count; ++i)
        meshes.push_back(make_cube(5., 5., 0.96));
    Test::init_print(std::move(meshes), print, model, config, nullptr, false);

    Calib_Params params;
    params.mode = CalibMode::Calib_PA_Pattern;
    params.start = 0.07;
    params.end = 0.13;
    params.step = 0.005;
    params.print_numbers = true;
    auto &info = model.plates_custom_gcodes[0];
    for (size_t i = 0; i < count; ++i) {
        ModelObject &handle = *model.objects[i];
        handle.instances.front()->set_offset(Vec3d(80., 103. + 75. * i, 0.));
        handle.ensure_on_bed();
        if (custom != nullptr) {
            info.mode = CustomGCode::SingleExtruder;
            info.gcodes.push_back({0.48, CustomGCode::Custom, 0, "", *custom});
            continue;
        }

        CalibPressureAdvancePattern pattern(params, config, false, handle, Vec3d::Zero());
        auto generated = pattern.generate_custom_gcodes(config, false, handle, Vec3d::Zero());
        REQUIRE(generated.gcodes.size() == pattern_layers);
        if (fixture.edit.rfind("historical ", 0) == 0 && !config.opt_bool("use_relative_e_distances") &&
            (!fixture.batch || i == 1 || fixture.edit == "historical continuous batch"))
            make_continuous_layer(generated, fixture.edit);
        if (fixture.legacy) {
            // Recreate the save format after #3314 and before #14440/#14473:
            // the pattern walls have comments, but no role tags or final reset.
            for (auto &item : generated.gcodes) {
                std::istringstream lines(item.extra);
                std::string text;
                for (std::string line; std::getline(lines, line);)
                    if (line.rfind(";TYPE:", 0) != 0)
                        text += line + "\n";
                item.extra = std::move(text);
            }
            if (!config.opt_bool("use_relative_e_distances")) {
                std::string &last = generated.gcodes.back().extra;
                const size_t reset = last.rfind("\nG92 E0");
                REQUIRE(reset != std::string::npos);
                const size_t next = last.find('\n', reset + 1);
                REQUIRE(next != std::string::npos);
                last.erase(reset + 1, next - reset);
            }
        }
        if (i == 0) {
            info = std::move(generated);
            if (fixture.live)
                model.calib_pa_pattern = std::make_unique<CalibPressureAdvancePattern>(pattern);
        } else {
            for (size_t layer = 0; layer < generated.gcodes.size(); ++layer) {
                if (layer == 1 && fixture.edit == "message between")
                    info.gcodes[layer].extra += pattern_message;
                info.gcodes[layer].extra += generated.gcodes[layer].extra;
            }
        }
    }

    if (custom == nullptr) {
        auto &text = info.gcodes[1].extra;
        if (fixture.edit == "message before")
            text.insert(0, pattern_message);
        else if (fixture.edit == "message inside")
            text.insert(text.rfind(pattern_end), pattern_message);
        else if (fixture.edit == "message after")
            text += pattern_message;
        else if (fixture.edit == "CRLF") {
            for (size_t pos = text.find('\n'); pos != std::string::npos; pos = text.find('\n', pos + 2))
                text.insert(pos, "\r");
        } else if (fixture.edit == "trimmed")
            text.pop_back();
    }

    if (fixture.neutralize_unsupported) {
        std::string &rejected = (fixture.legacy ? info.gcodes.back() : info.gcodes[1]).extra;
        REQUIRE(rejected.find(pattern_begin) != std::string::npos);
        neutralize_pattern_markers(rejected);
        REQUIRE(rejected.find(pattern_begin) == std::string::npos);
    }

    if (fixture.reload) {
        const CustomGCode::Info original = info;
        const ScopedTemporaryFile file(".3mf");
        StoreParams store;
        store.path = file.string();
        store.model = &model;
        store.config = &config;
        store.strategy = SaveStrategy::Zip64 | SaveStrategy::Silence;
        REQUIRE(store_bbs_3mf(store));

        Model loaded;
        DynamicPrintConfig loaded_config = DynamicPrintConfig::full_print_config();
        ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
        ImportedPatternResources resources;
        bool bbs = false, orca = false;
        Semver version;
        const std::string path = file.string();
        REQUIRE(load_bbs_3mf(path.c_str(), &loaded_config, &substitutions, &loaded,
                             &resources.plates, &resources.presets, &bbs, &orca, &version, nullptr,
                             LoadStrategy::LoadModel | LoadStrategy::LoadConfig));
        REQUIRE_FALSE(loaded.calib_pa_pattern);
        REQUIRE(loaded.plates_custom_gcodes.count(0) == 1);
        REQUIRE(loaded.plates_custom_gcodes.at(0) == original);
        REQUIRE(loaded_config.opt_bool("use_relative_e_distances") == config.opt_bool("use_relative_e_distances"));
        if (fixture.retraction_after_reload)
            loaded_config.set_deserialize_strict("retraction_length", std::to_string(*fixture.retraction_after_reload));
        Print reloaded_print;
        reloaded_print.apply(loaded, loaded_config);
        REQUIRE(reloaded_print.calib_mode() == CalibMode::Calib_None);
        REQUIRE(reloaded_print.validate().string.empty());
        return Test::gcode(reloaded_print);
    }
    print.apply(model, config);
    if (custom == nullptr && fixture.live)
        print.set_calib_params(params);
    REQUIRE(print.validate().string.empty());
    return Test::gcode(print);
}

struct ExtrusionMove
{
    Vec3d endpoint;
    double xy_distance;
    double delta;
    size_t layer;
    bool pattern;
    std::string command;
};

struct PatternExtrusions
{
    std::array<size_t, pattern_layers> blocks{};
    std::vector<ExtrusionMove> moves;
    std::vector<std::string> firmware_retractions;
};

// Read continuous physical E deltas, including E-only moves, without treating
// G92 as a filament movement. Record the region of every motion.
PatternExtrusions read_pattern_extrusions(const std::string &gcode, bool relative)
{
    const size_t end = gcode.find("; EXECUTABLE_BLOCK_END");
    REQUIRE(end != std::string::npos);
    PatternExtrusions result;
    bool mode_seen = false, inside = false;
    int layer = -1;
    double e = 0.;
    GCodeReader reader;
    reader.parse_buffer(gcode.substr(0, end), [&](GCodeReader &r, const GCodeReader::GCodeLine &line) {
        if (line.raw() == ";LAYER_CHANGE") {
            REQUIRE_FALSE(inside);
            ++layer;
            REQUIRE(layer < int(pattern_layers));
        } else if (line.raw() == pattern_begin) {
            REQUIRE_FALSE(inside);
            REQUIRE(layer >= 0);
            inside = true;
            ++result.blocks[size_t(layer)];
        } else if (line.raw() == pattern_end) {
            REQUIRE(inside);
            inside = false;
        } else if (line.cmd_is("M82") || line.cmd_is("M83")) {
            REQUIRE(line.cmd_is(relative ? "M83" : "M82"));
            mode_seen = true;
        } else if (line.cmd_is("G92") && line.has_e())
            e = line.precise_value(E);
        else if (line.cmd_is("G10") || line.cmd_is("G11")) {
            if (line.comment() == " retract" || line.comment() == " unretract")
                result.firmware_retractions.emplace_back(line.cmd());
        } else if (line.has_e() && (line.cmd_is("G0") || line.cmd_is("G1") ||
                                    line.cmd_is("G2") || line.cmd_is("G3"))) {
            REQUIRE(mode_seen);
            REQUIRE(layer >= 0);
            REQUIRE_FALSE(r.relative_xyz());
            const double target = line.precise_value(E);
            const double delta = relative ? target : target - e;
            e = relative ? e + target : target;
            result.moves.push_back({Vec3d(line.new_X(r), line.new_Y(r), line.new_Z(r)), line.dist_XY(r),
                                    delta, size_t(layer), inside, line.raw()});
        }
    });
    REQUIRE(mode_seen);
    REQUIRE_FALSE(inside);
    REQUIRE(layer == int(pattern_layers) - 1);
    return result;
}

void check_pattern_extrusion(DynamicPrintConfig config, const PatternFixture &fixture)
{
    const bool firmware = config.opt_bool("use_firmware_retraction");
    const double pattern_retract = config.option<ConfigOptionFloats>("retraction_length")->get_at(0);
    const auto *override_retract = config.option<ConfigOptionFloatsNullable>("filament_retraction_length");
    const double handle_retract = (override_retract == nullptr || override_retract->is_nil(0)) ? fixture.retraction_after_reload.value_or(pattern_retract) : override_retract->get_at(0);
    const double extra = config.option<ConfigOptionFloats>("retract_restart_extra")->get_at(0);
    const bool long_travel = config.option<ConfigOptionFloats>("retraction_minimum_travel")->get_at(0) > 10.;
    const auto export_mode = [&](bool relative) {
        auto mode_config = config;
        mode_config.set_deserialize_strict("use_relative_e_distances", relative ? "1" : "0");
        const std::string flavor = mode_config.opt_serialize("gcode_flavor");
        if (relative && (flavor == "marlin" || flavor == "marlin2"))
            mode_config.set_deserialize_strict("before_layer_change_gcode", "G92 E0");
        const std::string gcode = export_fixture(mode_config, fixture);
        if (fixture.edit.rfind("message ", 0) == 0) {
            const size_t message = gcode.find(pattern_message);
            REQUIRE(message != std::string::npos);
            CHECK(gcode.find(pattern_message, message + pattern_message.size()) == std::string::npos);
            // The edited message must stay in its original position relative to
            // the block markers, even when it is between concatenated patterns.
            if (fixture.edit == "message before" || fixture.edit == "message between")
                CHECK(gcode.find(pattern_begin, message) != std::string::npos);
            if (fixture.edit == "message inside")
                CHECK(gcode.rfind(pattern_begin, message) > gcode.rfind(pattern_end, message));
            else
                CHECK(gcode.rfind(pattern_end, message) > gcode.rfind(pattern_begin, message));
        }
        return gcode;
    };
    const auto relative = read_pattern_extrusions(export_mode(true), true);
    const std::string absolute_gcode = export_mode(false);
    const auto absolute = read_pattern_extrusions(absolute_gcode, false);
    PatternExtrusions untouched;
    const bool historical = fixture.edit.rfind("historical ", 0) == 0;
    if (fixture.legacy || historical) {
        PatternFixture neutral = fixture;
        neutral.neutralize_unsupported = true;
        auto absolute_config = config;
        absolute_config.set_deserialize_strict("use_relative_e_distances", "0");
        // A rejected item must not change any executable instructions or the
        // following live writer state, even when other layers are recognized.
        std::string neutral_gcode = export_fixture(absolute_config, neutral);
        // Ensure the control really bypassed recognition of the selected item.
        REQUIRE(neutral_gcode.find("; start ordinary custom G-code") != std::string::npos);
        CHECK(executable_commands(absolute_gcode) == executable_commands(neutral_gcode));
        neutralize_pattern_markers(neutral_gcode, true);
        untouched = read_pattern_extrusions(neutral_gcode, false);
        REQUIRE(untouched.moves.size() == absolute.moves.size());
    }
    for (size_t blocks : relative.blocks)
        REQUIRE(blocks == (fixture.batch ? 2 : 1));
    REQUIRE(absolute.blocks == relative.blocks);
    REQUIRE_FALSE(relative.moves.empty());
    REQUIRE(absolute.moves.size() == relative.moves.size());
    CHECK(absolute.firmware_retractions == relative.firmware_retractions);
    if (firmware) {
        REQUIRE_FALSE(relative.firmware_retractions.empty());
        for (size_t i = 0; i < relative.firmware_retractions.size(); ++i)
            CHECK(relative.firmware_retractions[i] == (i % 2 == 0 ? "G10" : "G11"));
    }

    // Check the physical retraction pairs and the flow of each region's first
    // extrusion independently in the relative control, then compare all moves.
    std::array<std::array<bool, 2>, pattern_layers> deposited{};
    std::array<bool, pattern_layers> handle_started{};
    bool retracted = false;
    for (size_t i = 0; i < relative.moves.size(); ++i) {
        const auto &expected = relative.moves[i];
        const auto &actual = absolute.moves[i];
        CAPTURE(i, expected.layer, expected.pattern, expected.command, actual.command);
        REQUIRE(actual.layer == expected.layer);
        REQUIRE(actual.pattern == expected.pattern);
        REQUIRE_THAT((actual.endpoint - expected.endpoint).norm(), Catch::Matchers::WithinAbs(0., 0.001));
        REQUIRE((actual.xy_distance == 0.) == (expected.xy_distance == 0.));
        // Resetless historical final layers and continuous-coordinate items
        // are deliberately unsupported. The neutral export above verifies
        // their original behavior. Every other layer retains the M83 control.
        if (!(fixture.legacy && expected.layer == pattern_layers - 1) && !(historical && expected.layer == 1))
            CHECK_THAT(actual.delta, Catch::Matchers::WithinAbs(expected.delta, 0.00003));
        else
            CHECK_THAT(actual.delta, Catch::Matchers::WithinAbs(untouched.moves[i].delta, 0.00003));
        if (!expected.pattern && !handle_started[expected.layer]) {
            if (expected.layer > 0 && long_travel)
                CHECK(expected.xy_distance > 0.);
            handle_started[expected.layer] = true;
        }
        if (expected.xy_distance == 0.) {
            const double retract = expected.pattern ? pattern_retract : handle_retract;
            CHECK_FALSE(firmware);
            CHECK(retract > 0.);
            CHECK_THAT(expected.delta, Catch::Matchers::WithinAbs(retracted ? retract + extra : -retract, 0.00003));
            retracted = !retracted;
        } else {
            CHECK_FALSE(retracted);
            CHECK(expected.delta > 0.);
            bool &first = deposited[expected.layer][expected.pattern ? 0 : 1];
            if (!first) {
                const double e_per_mm = Flow(expected.layer == 0 ? 0.56 : 0.45, 0.24, 0.4).mm3_per_mm()
                                      / (PI * 1.75 * 1.75 / 4.);
                CHECK_THAT(expected.delta / expected.xy_distance, Catch::Matchers::WithinRel(e_per_mm, 0.005));
                first = true;
            }
        }
    }
    for (const auto &layer : deposited) {
        CHECK(layer[0]);
        CHECK(layer[1]);
    }
}

} // namespace

TEST_CASE("PA pattern and handle preserve extrusion across each layer boundary", "[Calib][GCode][Regression]")
{
    const bool exclude_object = GENERATE(false, true);
    const bool live_calibration = GENERATE(true, false);
    const bool long_minimum_travel = GENERATE(false, true);
    CAPTURE(exclude_object, live_calibration, long_minimum_travel);
    PatternFixture fixture;
    fixture.live = live_calibration;
    check_pattern_extrusion(pattern_print_config(false, exclude_object, long_minimum_travel), fixture);
}

TEST_CASE("PA pattern handoffs preserve extrusion with retraction variants and saved batches", "[Calib][GCode][Regression]")
{
    const std::string variant = GENERATE("no retraction", "firmware retraction", "restart extra", "saved batch",
                                         "legacy saved batch", "legacy comments off batch", "historical mixed", "historical late reset", "historical terminal reset", "historical zero retract terminal", "historical concatenated",
                                         "historical continuous batch", "absolute commands", "marlin", "marlin2", "reprapfirmware", "repetier", "no comments",
                                         "message before", "message inside", "message after", "message between", "CRLF", "trimmed");
    CAPTURE(variant);
    PatternFixture fixture;
    fixture.legacy = variant.rfind("legacy ", 0) == 0;
    fixture.batch = variant == "saved batch" || fixture.legacy || variant == "message between" ||
                    variant == "historical concatenated" || variant == "historical continuous batch";
    fixture.reload = fixture.batch || variant.rfind("message ", 0) == 0 || variant.rfind("historical ", 0) == 0;
    fixture.edit = variant;
    auto config = pattern_print_config(false, false, false);
    config.set_deserialize_strict({
        {"retraction_length", (variant == "no retraction" || variant == "historical zero retract terminal") ? "0" : "5"},
        {"use_firmware_retraction", variant == "firmware retraction" ? "1" : "0"},
        {"retract_restart_extra", variant == "restart extra" ? "0.1" : "0"},
        {"gcode_comments", (variant == "no comments" || variant == "legacy comments off batch") ? "0" : "1"},
    });
    if (variant == "marlin" || variant == "marlin2" || variant == "reprapfirmware" || variant == "repetier")
        config.set_deserialize_strict("gcode_flavor", variant);
    check_pattern_extrusion(config, fixture);
}

TEST_CASE("PA pattern extrusion survives filament overrides and retraction changes after reload", "[Calib][GCode][Regression]")
{
    const double generated_retraction = GENERATE(0., 2.2, 5.);
    const double effective_retraction = GENERATE(0., 1.3);
    const bool reload = GENERATE(false, true);
    CAPTURE(generated_retraction, effective_retraction, reload);
    PatternFixture fixture;
    fixture.reload = reload;
    auto config = pattern_print_config(false, false, false);
    config.set_deserialize_strict("retraction_length", std::to_string(generated_retraction));
    if (reload)
        fixture.retraction_after_reload = effective_retraction;
    else
        config.set_deserialize_strict("filament_retraction_length", std::to_string(effective_retraction));
    if (generated_retraction == 0. && effective_retraction > 0.)
        config.set_deserialize_strict("gcode_comments", "0");
    if (generated_retraction == 2.2 && effective_retraction == 1.3)
        config.set_deserialize_strict("gcode_flavor", "marlin"); // shipped Artillery X3 Plus / PLA Basic retraction values
    check_pattern_extrusion(config, fixture);
}

TEST_CASE("Firmware-retracted PA patterns ignore the filament retraction length override", "[Calib][GCode][Regression]")
{
    const bool reload = GENERATE(false, true);
    PatternFixture fixture;
    fixture.reload = reload;
    auto config = pattern_print_config(false, false, false);
    config.set_deserialize_strict({{"use_firmware_retraction", "1"}, {"filament_retraction_length", "0.8"}});
    check_pattern_extrusion(config, fixture);
}

TEST_CASE("User custom G-code with pattern-like comments is unchanged during export", "[Calib][GCode][Regression]")
{
    // Detailed malformed structure and writer-state checks live in the core
    // test. Keep two ordinary export controls for the integration boundary.
    const bool exact_markers = GENERATE(false, true);
    const std::string body = "SET_PRESSURE_ADVANCE ADVANCE=0.07 ; Override pressure advance value\n"
                             "G1 X82 Y103 E0.1\nG1 X83 Y104 E0.2\nG92 E0\n";
    const std::string begin = exact_markers ? pattern_begin : pattern_begin + " (notes)";
    const std::string custom = "M117 Custom message\n" + begin + "\n" + body + pattern_end + "\n";
    std::string neutral = custom;
    neutralize_pattern_markers(neutral);
    const PatternFixture fixture{};
    const auto export_custom = [&](const std::string &extra) {
        return export_fixture(pattern_print_config(false, false, false), fixture, &extra);
    };
    const std::string candidate = export_custom(custom);
    REQUIRE(candidate.find(begin) != std::string::npos);
    CHECK(executable_commands(candidate) == executable_commands(export_custom(neutral)));
}
