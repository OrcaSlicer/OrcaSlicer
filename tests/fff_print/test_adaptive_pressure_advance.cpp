#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/format.hpp"
#include <stdexcept>
#include <cstring>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "libslic3r/Config.hpp"
#include "libslic3r/GCode/AdaptivePAProcessor.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

// The speeds, in mm/s, the adaptive pressure advance comments report for the extrusions above the first layer.
static std::vector<double> adaptive_pa_speeds_above_first_layer(const std::string &gcode)
{
    const std::string token = "; APA Speed Used: ";
    std::vector<double> speeds;
    int layer = 0;
    std::istringstream stream(gcode);
    for (std::string line; std::getline(stream, line);) {
        if (line.rfind(";LAYER_CHANGE", 0) == 0)
            ++layer;
        else if (layer > 1 && line.rfind(token, 0) == 0)
            speeds.push_back(std::stod(line.substr(token.size())));
    }
    return speeds;
}

// The cooling buffer drops a G1 F that repeats the feedrate the preceding travel set, so the wall
// extrusion then inherits the travel feedrate without a G1 F line of its own.
TEST_CASE("Adaptive pressure advance reads the speed of an extrusion that inherits the travel feedrate", "[AdaptivePressureAdvance]")
{
    const int travel_speed = GENERATE(120, 150);
    DYNAMIC_SECTION("travel speed " << travel_speed) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict({
            { "gcode_flavor",                      "marlin2" },
            { "gcode_comments",                    1 },
            { "enable_pressure_advance",           "1" },
            { "adaptive_pressure_advance",         "1" },
            { "adaptive_pressure_advance_model",   "0.08,1,4000\n0.04,20,4000\n0.08,1,100000\n0.04,20,100000" },
            { "pressure_advance",                  "0.08" },
            { "wall_loops",                        1 },
            { "sparse_infill_density",             0 },
            { "top_shell_layers",                  0 },
            { "bottom_shell_layers",               0 },
            { "skirt_loops",                       0 },
            { "brim_type",                         "no_brim" },
            { "initial_layer_speed",               30 },
            // the wall speed must not be capped by the volumetric limit
            { "filament_max_volumetric_speed",     "200" },
            { "outer_wall_speed",                  150 },
            { "inner_wall_speed",                  150 },
            { "travel_speed",                      travel_speed },
            { "initial_layer_travel_speed",        travel_speed },
            { "slow_down_for_layer_cooling",       "0" },
            { "slow_down_layer_time",              "0" },
            { "enable_overhang_speed",             "0" },
            { "wipe",                              "0" },
            { "retraction_length",                 "0" },
        });
        const std::string gcode = slice({ cube(20) }, config);

        const std::vector<double> speeds = adaptive_pa_speeds_above_first_layer(gcode);
        REQUIRE(!speeds.empty());
        // every wall above the first layer prints at the wall speed, whatever the travel speed
        for (const double speed : speeds)
            CHECK_THAT(speed, Catch::Matchers::WithinAbs(150.0, 0.01));
    }
}

TEST_CASE("The adaptive pressure advance model validator ignores whitespace around the values", "[AdaptivePressureAdvance]")
{
    CHECK(AdaptivePAProcessor::validate_adaptive_pa_model("0.027, 8.1416, 2000.0\n0.017,\t20.354, 10000.0").empty());
    CHECK(AdaptivePAProcessor::validate_adaptive_pa_model("0.027,8.1416,2000.0\n0.017,20.354,10000.0").empty());
    // the values themselves are still checked, and whitespace inside a number is not a number
    CHECK_FALSE(AdaptivePAProcessor::validate_adaptive_pa_model("0.027, 0, 2000.0").empty());
    CHECK_FALSE(AdaptivePAProcessor::validate_adaptive_pa_model("0.0 27, 8.1416, 2000.0").empty());
    CHECK_FALSE(AdaptivePAProcessor::validate_adaptive_pa_model("0.027, 8.1416, x").empty());
}

TEST_CASE("The default adaptive pressure advance model holds no measurements", "[AdaptivePressureAdvance]")
{
    const std::string default_model = DynamicPrintConfig::full_print_config().opt_string("adaptive_pressure_advance_model", 0u);
    CHECK_FALSE(AdaptivePAProcessor::adaptive_pa_model_has_measurements(default_model));
    CHECK_FALSE(AdaptivePAProcessor::adaptive_pa_model_has_measurements(""));
    CHECK(AdaptivePAProcessor::adaptive_pa_model_has_measurements("0.04,3.96,3000"));
}

// The warnings Print::validate raises about the adaptive pressure advance models, one per filament,
// when a cube is printed with the given filament.
static std::vector<std::string> adaptive_pa_model_warnings(const std::vector<std::string> &models, int filament = 1)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        // the default config fails validation on relative extrusion without a G92 E0 at each layer
        { "use_relative_e_distances",  "0" },
    });
    for (const char *key : { "enable_pressure_advance", "adaptive_pressure_advance" })
        config.option<ConfigOptionBools>(key)->values.assign(models.size(), true);
    // the filament count is the number of filament diameters
    config.option<ConfigOptionFloats>("filament_diameter")->values.assign(models.size(), 1.75);
    // set as a value so that an empty model stays one filament column, as a preset holds it
    config.option<ConfigOptionStrings>("adaptive_pressure_advance_model")->values = models;
    for (const char *key : { "outer_wall_filament_id", "inner_wall_filament_id", "sparse_infill_filament_id",
                             "internal_solid_filament_id", "top_surface_filament_id", "bottom_surface_filament_id" })
        config.option<ConfigOptionInt>(key)->value = filament;
    Print print;
    Model model_instance;
    init_print({ cube(20) }, print, model_instance, config);
    std::vector<StringObjectException> warnings;
    const StringObjectException error = print.validate(&warnings);
    INFO(error.string);
    REQUIRE(error.string.empty());
    std::vector<std::string> texts;
    for (const StringObjectException &warning : warnings)
        if (warning.opt_key == "adaptive_pressure_advance_model")
            texts.push_back(warning.string);
    return texts;
}

static std::vector<std::string> adaptive_pa_model_warnings(const std::string &model)
{
    return adaptive_pa_model_warnings(std::vector<std::string>{ model });
}

TEST_CASE("Slicing warns when adaptive pressure advance is enabled without a model", "[AdaptivePressureAdvance]")
{
    const std::string default_model = DynamicPrintConfig::full_print_config().opt_string("adaptive_pressure_advance_model", 0u);
    const std::string model = GENERATE_COPY(default_model, std::string());
    const std::vector<std::string> warnings = adaptive_pa_model_warnings(model);
    REQUIRE(warnings.size() == 1);
    CHECK(warnings.front().find("no measurements") != std::string::npos);
}

TEST_CASE("Slicing accepts an adaptive pressure advance model typed with spaces after the commas", "[AdaptivePressureAdvance]")
{
    CHECK(adaptive_pa_model_warnings("0.027, 8.1416, 2000.0\n0.027, 20.354, 2000.0\n0.017, 8.1416, 10000.0\n0.017, 20.354, 10000.0").empty());
}

TEST_CASE("Slicing warns about an adaptive pressure advance model whose flow is not above its pressure advance", "[AdaptivePressureAdvance]")
{
    const std::vector<std::string> warnings = adaptive_pa_model_warnings("0.5,0.2,2000\n0.4,0.1,10000");
    REQUIRE(warnings.size() == 1);
    CHECK(warnings.front().find("invalid values") != std::string::npos);
}

TEST_CASE("Slicing names the filament and the line of an invalid adaptive pressure advance model", "[AdaptivePressureAdvance]")
{
    // a period where the comma belongs leaves the second line with two values
    const std::vector<std::string> warnings = adaptive_pa_model_warnings("0.07,4.71,500\n0.04.7.53,1000\n0.035,9.41,1000");
    REQUIRE(warnings.size() == 1);
    CHECK(warnings.front().find("filament 1") != std::string::npos);
    CHECK(warnings.front().find("Line 2") != std::string::npos);
}

TEST_CASE("Slicing names the second filament when its adaptive pressure advance model is invalid", "[AdaptivePressureAdvance]")
{
    const std::vector<std::string> warnings = adaptive_pa_model_warnings({ "0.07,4.71,500\n0.035,9.41,1000", "0.07,4.71,500\n0.04.7.53,1000" }, 2);
    REQUIRE(warnings.size() == 1);
    CHECK(warnings.front().find("filament 2") != std::string::npos);
    CHECK(warnings.front().find("Line 2") != std::string::npos);
}

// Exercise the real emitter and PA postprocessor with the long fractional flow
// values produced by fine layers, and the acceleration limits of fast printers.
TEST_CASE("Adaptive pressure advance comments retain every field for fine layers", "[AdaptivePressureAdvance][Regression]")
{
    const double layer_height = GENERATE(0.02, 0.08, 0.2);
    const int acceleration = GENERATE(1000, 10000, 100000);
    CAPTURE(layer_height, acceleration);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"gcode_flavor", "marlin2"}, {"gcode_comments", "1"},
        {"enable_pressure_advance", "1"}, {"adaptive_pressure_advance", "1"},
        {"adaptive_pressure_advance_model", "0.08,1,1000\n0.04,20,1000\n0.08,1,100000\n0.04,20,100000"},
        {"layer_height", layer_height}, {"initial_layer_print_height", layer_height},
        {"nozzle_diameter", "0.2"}, {"line_width", "0.23"}, {"outer_wall_line_width", "0.23"},
        {"wall_loops", "1"}, {"sparse_infill_density", "0"},
        {"top_shell_layers", "0"}, {"bottom_shell_layers", "0"},
        {"skirt_loops", "0"}, {"brim_type", "no_brim"},
        {"default_acceleration", acceleration}, {"outer_wall_acceleration", acceleration},
        {"initial_layer_acceleration", acceleration},
        {"machine_max_acceleration_extruding", "100000,100000"},
        {"enable_overhang_speed", "0"}, {"slow_down_for_layer_cooling", "0"}
    });
    const std::string output = slice({cube(1)}, config);
    const std::regex complete(R"(; PA_CHANGE:T\d+ MM3MM:[0-9.eE+-]+ ACCEL:\d+ BR:[01] RC:[01] OV:[01])");
    std::istringstream stream(output);
    size_t comments = 0;
    for (std::string line; std::getline(stream, line);) {
        if (line.rfind("; PA_CHANGE:", 0) != 0)
            continue;
        CAPTURE(line);
        CHECK(std::regex_match(line, complete));
        CHECK(line.size() < 64);
        ++comments;
    }
    CHECK(comments > 0);
}

TEST_CASE("Bounded G-code formatting accepts an exact fit and rejects truncation", "[AdaptivePressureAdvance][Regression]")
{
    char buffer[8];
    CHECK(checked_snprintf(buffer, "%s", "1234567") == 7);
    CHECK(std::strcmp(buffer, "1234567") == 0);
    CHECK_THROWS_AS(checked_snprintf(buffer, "%s", "12345678"), std::length_error);
    CHECK(buffer[7] == '\0');
    char empty[1];
    CHECK(checked_snprintf(empty, "%s", "") == 0);
    CHECK_THROWS_AS(checked_snprintf(empty, "%s", "x"), std::length_error);
}

TEST_CASE("Bounded PA formatting reports a comment too long for the emitter buffer", "[AdaptivePressureAdvance][Regression]")
{
    char buffer[64];
    CHECK_THROWS_AS(checked_snprintf(buffer, ";%sT%u MM3MM:%g ACCEL:%u BR:%d RC:%d OV:%d\n",
        " PA_CHANGE:", 100u, 0.000123456, 1000000u, 0, 1, 0), std::length_error);
    CHECK(buffer[63] == '\0');
}
