#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/generators/catch_generators_range.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <libslic3r/Config.hpp>
#include <nlohmann/json.hpp>

#include <cstddef>
#include <functional>
#include <limits>
#include <string>
#include <utility>
#include <vector>

#include "catch2/matchers/catch_matchers.hpp"
#include "libslic3r/CalibrationRecipe.hpp"
#include "libslic3r/CalibrationRequest.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/calib.hpp"

using namespace Slic3r;
using Catch::Matchers::WithinAbs;

namespace {

CalibrationRequest make_request(const char* calibration_id)
{
    CalibrationRequest request;
    request.calibration_id     = calibration_id;
    request.params.filament_id = 2;
    request.params.extruder_id = 1;
    return request;
}

DynamicPrintConfig printer_with_flavor(GCodeFlavor flavor)
{
    DynamicPrintConfig printer = DynamicPrintConfig::full_print_config();
    printer.set_key_value("gcode_flavor", new ConfigOptionEnum<GCodeFlavor>(flavor));
    return printer;
}

CalibrationRequestDecodeResult roundtrip(const CalibrationRequest& request)
{
    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());

    const CalibrationRequestDecodeResult decoded = decode_calibration_request(request.calibration_id, encoded.parameters);
    REQUIRE(decoded.ok());
    CHECK(decoded.request.calibration_id == request.calibration_id);
    CHECK(decoded.request.params.mode == request.params.mode);
    CHECK(decoded.request.params.filament_id == request.params.filament_id);
    CHECK(decoded.request.params.extruder_id == request.params.extruder_id);
    return decoded;
}

void check_list(const std::vector<double>& decoded, const std::vector<double>& expected)
{
    REQUIRE(decoded.size() == expected.size());
    for (std::size_t i = 0; i < expected.size(); ++i)
        CHECK_THAT(decoded[i], WithinAbs(expected[i], 0.0));
}

CalibrationRequest pa_pattern_request(std::size_t speeds, std::size_t accelerations)
{
    CalibrationRequest request = make_request(kCalibrationIdPressureAdvance);
    request.params.mode        = CalibMode::Calib_PA_Pattern;
    request.params.start       = 0.0;
    request.params.end         = 0.08;
    request.params.step        = 0.005;
    request.params.speeds.assign(speeds, 100.0);
    request.params.accelerations.assign(accelerations, 1000.0);
    return request;
}

nlohmann::json number_array(std::size_t count, double value)
{
    nlohmann::json array = nlohmann::json::array();
    for (std::size_t i = 0; i < count; ++i)
        array.push_back(value);
    return array;
}

CalibrationRequest ramp_request(const char* id, CalibMode mode, double start, double end, double step)
{
    CalibrationRequest request = make_request(id);
    request.params.mode        = mode;
    request.params.start       = start;
    request.params.end         = end;
    request.params.step        = step;
    return request;
}

} // namespace

TEST_CASE("Calibration request ids match the desktop registry ids", "[CalibrationRequest]")
{
    CHECK(std::string(kCalibrationRequestProvider) == "orca");
    CHECK(std::string(kCalibrationIdTemperature) == "orca.calibration.temperature");
    CHECK(std::string(kCalibrationIdMaxVolumetric) == "orca.calibration.max_volumetric");
    CHECK(std::string(kCalibrationIdPressureAdvance) == "orca.calibration.pressure_advance");
    CHECK(std::string(kCalibrationIdFlowRatio) == "orca.calibration.flow_ratio");
    CHECK(std::string(kCalibrationIdRetraction) == "orca.calibration.retraction");
    CHECK(std::string(kCalibrationIdCornering) == "orca.calibration.cornering");
    CHECK(std::string(kCalibrationIdInputShapingFrequency) == "orca.calibration.input_shaping.frequency");
    CHECK(std::string(kCalibrationIdInputShapingDamping) == "orca.calibration.input_shaping.damping");
    CHECK(std::string(kCalibrationIdVfa) == "orca.calibration.vfa");
}

TEST_CASE("Pressure advance requests round-trip in all three modes", "[CalibrationRequest]")
{
    const CalibMode mode = GENERATE(CalibMode::Calib_PA_Line, CalibMode::Calib_PA_Pattern, CalibMode::Calib_PA_Tower);

    CalibrationRequest request   = make_request(kCalibrationIdPressureAdvance);
    request.params.mode          = mode;
    request.params.start         = 0.025;
    request.params.end           = 0.325;
    request.params.step          = 0.0125;
    request.params.print_numbers = mode == CalibMode::Calib_PA_Line;
    request.params.accelerations = {500.5, 1000.25};
    request.params.speeds        = {20.5, 40.25};

    const CalibrationRequestDecodeResult decoded = roundtrip(request);
    INFO("mode " << static_cast<int>(mode));
    CHECK_THAT(decoded.request.params.start, WithinAbs(request.params.start, 0.0));
    CHECK_THAT(decoded.request.params.end, WithinAbs(request.params.end, 0.0));
    CHECK_THAT(decoded.request.params.step, WithinAbs(request.params.step, 0.0));
    CHECK(decoded.request.params.print_numbers == request.params.print_numbers);
    check_list(decoded.request.params.accelerations, request.params.accelerations);
    check_list(decoded.request.params.speeds, request.params.speeds);
}

TEST_CASE("PA pattern workload is bounded before project preparation", "[CalibrationRequest]")
{
    SECTION("the documented 4 speeds x 5 accelerations case is accepted")
    {
        const CalibrationRequestDecodeResult decoded = roundtrip(pa_pattern_request(4, 5));
        CHECK(decoded.request.params.speeds.size() == 4);
        CHECK(decoded.request.params.accelerations.size() == 5);
    }

    SECTION("8 x 8 is the largest allowed square grid")
    {
        const CalibrationRequestDecodeResult decoded = roundtrip(pa_pattern_request(8, 8));
        CHECK(decoded.request.params.speeds.size() == 8);
        CHECK(decoded.request.params.accelerations.size() == 8);
    }

    SECTION("8 x 9 exceeds the test limit")
    {
        const CalibrationRequestEncodeResult encoded = encode_calibration_request(pa_pattern_request(8, 9));
        CHECK(encoded.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(encoded.error.empty());
        CHECK(encoded.error.find("pressure advance pattern") != std::string::npos);
        CHECK(encoded.parameters.empty());
    }

    SECTION("1024 x 1024 is rejected before it can arrange a million objects")
    {
        const CalibrationRequestEncodeResult encoded = encode_calibration_request(pa_pattern_request(1024, 1024));
        CHECK(encoded.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(encoded.error.empty());
        CHECK(encoded.parameters.empty());
    }

    SECTION("an empty speeds list counts as one default speed")
    {
        const CalibrationRequestDecodeResult accepted = roundtrip(pa_pattern_request(0, 64));
        CHECK(accepted.request.params.speeds.empty());
        CHECK(accepted.request.params.accelerations.size() == 64);

        const CalibrationRequestEncodeResult rejected = encode_calibration_request(pa_pattern_request(0, 65));
        CHECK(rejected.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(rejected.error.empty());
        CHECK(rejected.parameters.empty());
    }

    SECTION("an empty accelerations list counts as one default acceleration")
    {
        const CalibrationRequestDecodeResult accepted = roundtrip(pa_pattern_request(64, 0));
        CHECK(accepted.request.params.speeds.size() == 64);
        CHECK(accepted.request.params.accelerations.empty());

        const CalibrationRequestEncodeResult rejected = encode_calibration_request(pa_pattern_request(65, 0));
        CHECK(rejected.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(rejected.error.empty());
    }

    SECTION("a full list with an empty counterpart cannot bypass the bound")
    {
        const CalibrationRequestEncodeResult empty_accels = encode_calibration_request(pa_pattern_request(1024, 0));
        CHECK(empty_accels.status == CalibrationRequestStatus::Invalid);
        CHECK(empty_accels.parameters.empty());

        const CalibrationRequestEncodeResult empty_speeds = encode_calibration_request(pa_pattern_request(0, 1024));
        CHECK(empty_speeds.status == CalibrationRequestStatus::Invalid);
        CHECK(empty_speeds.parameters.empty());
    }

    SECTION("decode enforces the same bound")
    {
        const CalibrationRequestEncodeResult base = encode_calibration_request(pa_pattern_request(8, 8));
        REQUIRE(base.ok());

        nlohmann::json parameters                    = base.parameters;
        parameters["accelerations"]                  = number_array(9, 1000.0);
        const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdPressureAdvance, parameters);
        CHECK(decoded.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(decoded.error.empty());
        CHECK(decoded.request.calibration_id.empty());

        parameters                                     = base.parameters;
        parameters["speeds"]                           = number_array(1024, 100.0);
        parameters["accelerations"]                    = number_array(1024, 1000.0);
        const CalibrationRequestDecodeResult full_grid = decode_calibration_request(kCalibrationIdPressureAdvance, parameters);
        CHECK(full_grid.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(full_grid.error.empty());

        parameters                                        = base.parameters;
        parameters["speeds"]                              = nlohmann::json::array();
        parameters["accelerations"]                       = number_array(65, 1000.0);
        const CalibrationRequestDecodeResult empty_speeds = decode_calibration_request(kCalibrationIdPressureAdvance, parameters);
        CHECK(empty_speeds.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(empty_speeds.error.empty());
    }
}

TEST_CASE("PA derived step count is bounded before project preparation", "[CalibrationRequest]")
{
    SECTION("the 10 million step example is rejected")
    {
        CalibrationRequest request = pa_pattern_request(1, 1);
        request.params.start       = 0.0;
        request.params.end         = 10000.0;
        request.params.step        = 0.001;

        const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
        CHECK(encoded.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(encoded.error.empty());
        CHECK(encoded.parameters.empty());

        CalibrationRequest base                           = pa_pattern_request(1, 1);
        const CalibrationRequestEncodeResult base_encoded = encode_calibration_request(base);
        REQUIRE(base_encoded.ok());
        nlohmann::json parameters                    = base_encoded.parameters;
        parameters["start"]                          = 0.0;
        parameters["end"]                            = 10000.0;
        parameters["step"]                           = 0.001;
        const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdPressureAdvance, parameters);
        CHECK(decoded.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(decoded.error.empty());
        CHECK(decoded.request.calibration_id.empty());
    }

    SECTION("the documented 51-step pattern is accepted")
    {
        CalibrationRequest request                   = pa_pattern_request(1, 1);
        request.params.start                         = 0.0;
        request.params.end                           = 0.05;
        request.params.step                          = 0.001;
        const CalibrationRequestDecodeResult decoded = roundtrip(request);
        CHECK(decoded.request.params.speeds.size() == 1);
        CHECK(decoded.request.params.accelerations.size() == 1);
    }

    SECTION("256 steps are accepted and 257 are rejected")
    {
        CalibrationRequest request = pa_pattern_request(1, 1);
        request.params.start       = 0.0;
        request.params.end         = 0.255;
        request.params.step        = 0.001;
        CHECK(roundtrip(request).ok());

        request.params.end                           = 0.256;
        const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
        CHECK(encoded.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(encoded.error.empty());
        CHECK(encoded.parameters.empty());
    }

    SECTION("total pattern work across tests is bounded")
    {
        CalibrationRequest accepted = pa_pattern_request(8, 8);
        accepted.params.start       = 0.0;
        accepted.params.end         = 0.063;
        accepted.params.step        = 0.001;
        CHECK(roundtrip(accepted).ok()); // 64 tests x 64 steps = 4096

        CalibrationRequest rejected                  = accepted;
        rejected.params.end                          = 0.064; // 64 tests x 65 steps = 4160
        const CalibrationRequestEncodeResult encoded = encode_calibration_request(rejected);
        CHECK(encoded.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(encoded.error.empty());
        CHECK(encoded.parameters.empty());
    }

    SECTION("PA line uses the same derived count guard")
    {
        CalibrationRequest runaway = ramp_request(kCalibrationIdPressureAdvance, CalibMode::Calib_PA_Line, 0.0, 10000.0, 0.001);
        CHECK(encode_calibration_request(runaway).status == CalibrationRequestStatus::Invalid);

        CalibrationRequest normal = ramp_request(kCalibrationIdPressureAdvance, CalibMode::Calib_PA_Line, 0.0, 0.05, 0.001);
        CHECK(roundtrip(normal).ok());
    }
}

TEST_CASE("Ramp modes require a positive finite step and a safe range", "[CalibrationRequest]")
{
    const std::vector<CalibrationRequest> zero_step = {
        ramp_request(kCalibrationIdPressureAdvance, CalibMode::Calib_PA_Line, 0.0, 0.08, 0.0),
        ramp_request(kCalibrationIdPressureAdvance, CalibMode::Calib_PA_Pattern, 0.0, 0.08, 0.0),
        ramp_request(kCalibrationIdPressureAdvance, CalibMode::Calib_PA_Tower, 0.0, 0.1, 0.0),
        ramp_request(kCalibrationIdMaxVolumetric, CalibMode::Calib_Vol_speed_Tower, 5.0, 20.0, 0.0),
        ramp_request(kCalibrationIdRetraction, CalibMode::Calib_Retraction_tower, 0.0, 2.0, 0.0),
        ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, 40.0, 200.0, 0.0),
        ramp_request(kCalibrationIdTemperature, CalibMode::Calib_Temp_Tower, 240.0, 185.0, 0.0),
    };
    for (const CalibrationRequest& request : zero_step) {
        const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
        CHECK(encoded.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(encoded.error.empty());
        CHECK(encoded.parameters.empty());
    }

    const CalibrationRequest nonfinite = ramp_request(kCalibrationIdPressureAdvance, CalibMode::Calib_PA_Pattern, 0.0, 0.08,
                                                      std::numeric_limits<double>::infinity());
    CHECK(encode_calibration_request(nonfinite).status == CalibrationRequestStatus::Invalid);

    const CalibrationRequest reversed = ramp_request(kCalibrationIdPressureAdvance, CalibMode::Calib_PA_Pattern, 1.0, 1.0, 0.001);
    CHECK(encode_calibration_request(reversed).status == CalibrationRequestStatus::Invalid);

    const CalibrationRequest runaway_temperature = ramp_request(kCalibrationIdTemperature, CalibMode::Calib_Temp_Tower, 100000.0, 0.0, 5.0);
    CHECK(encode_calibration_request(runaway_temperature).status == CalibrationRequestStatus::Invalid);
}

TEST_CASE("Temperature requests round-trip test model and nozzle resize", "[CalibrationRequest]")
{
    const int test_model = GENERATE(0, 1);
    const bool resize    = GENERATE(false, true);

    CalibrationRequest request         = make_request(kCalibrationIdTemperature);
    request.params.mode                = CalibMode::Calib_Temp_Tower;
    request.params.start               = 240.0;
    request.params.end                 = 185.0;
    request.params.step                = 5.0;
    request.params.test_model          = test_model;
    request.params.nozzle_based_resize = resize;

    const CalibrationRequestDecodeResult decoded = roundtrip(request);
    CHECK_THAT(decoded.request.params.start, WithinAbs(240.0, 0.0));
    CHECK_THAT(decoded.request.params.end, WithinAbs(185.0, 0.0));
    CHECK_THAT(decoded.request.params.step, WithinAbs(5.0, 0.0));
    CHECK(decoded.request.params.test_model == test_model);
    CHECK(decoded.request.params.nozzle_based_resize == resize);
}

TEST_CASE("Max volumetric requests keep their raw numbers", "[CalibrationRequest]")
{
    CalibrationRequest request = make_request(kCalibrationIdMaxVolumetric);
    request.params.mode        = CalibMode::Calib_Vol_speed_Tower;
    request.params.start       = 4.5;
    request.params.end         = 22.25;
    request.params.step        = 0.125;

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());
    CHECK_THAT(encoded.parameters.at("start").get<double>(), WithinAbs(4.5, 0.0));
    CHECK_THAT(encoded.parameters.at("end").get<double>(), WithinAbs(22.25, 0.0));
    CHECK_THAT(encoded.parameters.at("step").get<double>(), WithinAbs(0.125, 0.0));

    const CalibrationRequestDecodeResult decoded = roundtrip(request);
    CHECK_THAT(decoded.request.params.start, WithinAbs(4.5, 0.0));
    CHECK_THAT(decoded.request.params.end, WithinAbs(22.25, 0.0));
    CHECK_THAT(decoded.request.params.step, WithinAbs(0.125, 0.0));
}

TEST_CASE("Flow ratio requests round-trip every desktop option", "[CalibrationRequest]")
{
    struct FlowCase
    {
        bool is_linear;
        int pass;
        InfillPattern pattern;
        const char* pattern_token;
    };
    const FlowCase test_case = GENERATE(Catch::Generators::values<FlowCase>({
        {false, 1, ipArchimedeanChords, "archimedeanchords"},
        {false, 1, ipMonotonic, "monotonic"},
        {false, 2, ipArchimedeanChords, "archimedeanchords"},
        {false, 2, ipMonotonic, "monotonic"},
        {true, 1, ipArchimedeanChords, "archimedeanchords"},
        {true, 1, ipMonotonic, "monotonic"},
        {true, 2, ipArchimedeanChords, "archimedeanchords"},
        {true, 2, ipMonotonic, "monotonic"},
    }));

    CalibrationRequest request   = make_request(kCalibrationIdFlowRatio);
    request.params.mode          = CalibMode::Calib_Flow_Rate;
    request.params.is_linear     = test_case.is_linear;
    request.params.pass          = test_case.pass;
    request.params.pattern       = test_case.pattern;
    request.params.filament_id   = 4;
    request.params.extruder_id   = 3;

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());
    CHECK(encoded.parameters.at("infill_pattern") == test_case.pattern_token);
    CHECK(encoded.parameters.at("filament_id") == 4);

    const CalibrationRequestDecodeResult decoded = roundtrip(request);
    CHECK(decoded.request.params.is_linear == test_case.is_linear);
    CHECK(decoded.request.params.pass == test_case.pass);
    CHECK(decoded.request.params.pattern == test_case.pattern);
    CHECK(decoded.request.params.filament_id == 4);
    CHECK(decoded.request.params.extruder_id == 3);
}

TEST_CASE("Flow ratio requests encode the exact version 1 parameter object", "[CalibrationRequest]")
{
    CalibrationRequest request   = make_request(kCalibrationIdFlowRatio);
    request.params.mode          = CalibMode::Calib_Flow_Rate;
    request.params.is_linear     = true;
    request.params.pass          = 2;
    request.params.pattern       = ipMonotonic;
    request.params.filament_id   = 4;
    request.params.extruder_id   = 3;

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());

    const nlohmann::json expected = {
        {"mode", "flow_ratio"},
        {"is_linear", true},
        {"pass", 2},
        {"infill_pattern", "monotonic"},
        {"filament_id", 4},
        {"extruder_id", 3},
    };
    CHECK(encoded.parameters == expected);

    CalibrationRecipe recipe;
    recipe.provider                = kCalibrationRequestProvider;
    recipe.calibration_id          = request.calibration_id;
    recipe.context.printer_preset  = "printer";
    recipe.context.process_preset  = "process";
    recipe.context.filament_preset = "filament";
    recipe.parameters              = encoded.parameters;

    const CalibrationRecipeSerializeResult serialized = serialize_calibration_recipe(recipe);
    REQUIRE(serialized.ok());
    const nlohmann::json document = nlohmann::json::parse(serialized.json);
    CHECK(document.at("version") == 1);
    CHECK(document.at("parameters") == expected);
}

TEST_CASE("Decoding a legacy flow ratio payload keeps distinct filament and extruder slots", "[CalibrationRequest]")
{
    // The saved v1 payload from before Calib_Params carried the flow options itself. Its JSON shape is
    // unchanged by that refactor, so decode must still recover both nonzero slot indexes.
    const nlohmann::json parameters = {
        {"mode", "flow_ratio"},
        {"is_linear", true},
        {"pass", 2},
        {"infill_pattern", "monotonic"},
        {"filament_id", 3},
        {"extruder_id", 2},
    };

    const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdFlowRatio, parameters);
    REQUIRE(decoded.ok());
    CHECK(decoded.request.params.mode == CalibMode::Calib_Flow_Rate);
    CHECK(decoded.request.params.is_linear);
    CHECK(decoded.request.params.pass == 2);
    CHECK(decoded.request.params.pattern == ipMonotonic);
    CHECK(decoded.request.params.filament_id == 3);
    CHECK(decoded.request.params.extruder_id == 2);
}

TEST_CASE("Flow-only fields do not leak into another calibration's encoding", "[CalibrationRequest]")
{
    CalibrationRequest request         = make_request(kCalibrationIdTemperature);
    request.params.mode                = CalibMode::Calib_Temp_Tower;
    request.params.start               = 230.0;
    request.params.end                 = 190.0;
    request.params.step                = 5.0;
    request.params.is_linear           = true;
    request.params.pass                = 2;
    request.params.pattern             = ipMonotonic;

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());

    const nlohmann::json expected = {
        {"mode", "temperature"},
        {"filament_index", 2},
        {"extruder_index", 1},
        {"start", 230.0},
        {"end", 190.0},
        {"step", 5.0},
        {"test_model", 0},
        {"nozzle_based_resize", true},
    };
    CHECK(encoded.parameters == expected);
    CHECK_FALSE(encoded.parameters.contains("is_linear"));
    CHECK_FALSE(encoded.parameters.contains("pass"));
    CHECK_FALSE(encoded.parameters.contains("infill_pattern"));
}

TEST_CASE("Retraction requests round-trip", "[CalibrationRequest]")
{
    CalibrationRequest request = make_request(kCalibrationIdRetraction);
    request.params.mode        = CalibMode::Calib_Retraction_tower;
    request.params.start       = 0.5;
    request.params.end         = 3.25;
    request.params.step        = 0.25;

    const CalibrationRequestDecodeResult decoded = roundtrip(request);
    CHECK_THAT(decoded.request.params.start, WithinAbs(0.5, 0.0));
    CHECK_THAT(decoded.request.params.end, WithinAbs(3.25, 0.0));
    CHECK_THAT(decoded.request.params.step, WithinAbs(0.25, 0.0));
}

TEST_CASE("VFA requests round-trip layer height selection", "[CalibrationRequest]")
{
    const double layer_height = GENERATE(0.0, 0.25);
    const bool resize         = GENERATE(false, true);

    CalibrationRequest request         = make_request(kCalibrationIdVfa);
    request.params.mode                = CalibMode::Calib_VFA_Tower;
    request.params.start               = 45.5;
    request.params.end                 = 180.25;
    request.params.step                = 7.5;
    request.params.vfa_layer_height    = layer_height;
    request.params.nozzle_based_resize = resize;

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());
    CHECK_FALSE(encoded.parameters.contains("requested_end"));
    CHECK_FALSE(encoded.parameters.contains("auto_adjust"));

    const CalibrationRequestDecodeResult decoded = roundtrip(request);
    CHECK_THAT(decoded.request.params.start, WithinAbs(45.5, 0.0));
    CHECK_THAT(decoded.request.params.end, WithinAbs(180.25, 0.0));
    CHECK_THAT(decoded.request.params.step, WithinAbs(7.5, 0.0));
    CHECK_THAT(decoded.request.params.vfa_layer_height, WithinAbs(layer_height, 0.0));
    CHECK(decoded.request.params.nozzle_based_resize == resize);
    CHECK_FALSE(decoded.request.vfa.has_value()); // legacy/no-auto-adjust request stays unchanged
}

TEST_CASE("VFA auto-adjust preserves the requested and resolved end speeds", "[CalibrationRequest]")
{
    CalibrationRequest request         = make_request(kCalibrationIdVfa);
    request.params.mode                = CalibMode::Calib_VFA_Tower;
    request.params.start               = 40.0;
    request.params.end                 = 150.0; // resolved end after auto-adjust lowered it
    request.params.step                = 10.0;
    request.params.vfa_layer_height    = 0.15;
    request.params.nozzle_based_resize = true;

    CalibrationVfaRequest vfa;
    vfa.requested_end = 200.0;
    vfa.auto_adjust   = true;
    request.vfa       = vfa;

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());
    CHECK_THAT(encoded.parameters.at("end").get<double>(), WithinAbs(150.0, 0.0));
    CHECK_THAT(encoded.parameters.at("requested_end").get<double>(), WithinAbs(200.0, 0.0));
    CHECK(encoded.parameters.at("auto_adjust") == true);

    const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdVfa, encoded.parameters);
    REQUIRE(decoded.ok());
    CHECK_THAT(decoded.request.params.end, WithinAbs(150.0, 0.0));
    REQUIRE(decoded.request.vfa.has_value());
    REQUIRE(decoded.request.vfa->requested_end.has_value());
    CHECK_THAT(*decoded.request.vfa->requested_end, WithinAbs(200.0, 0.0));
    REQUIRE(decoded.request.vfa->auto_adjust.has_value());
    CHECK(*decoded.request.vfa->auto_adjust == true);
}

TEST_CASE("VFA no-auto-adjust choice round-trips as an explicit false", "[CalibrationRequest]")
{
    CalibrationRequest request         = make_request(kCalibrationIdVfa);
    request.params.mode                = CalibMode::Calib_VFA_Tower;
    request.params.start               = 40.0;
    request.params.end                 = 200.0;
    request.params.step                = 10.0;
    request.params.vfa_layer_height    = 0.0;
    request.params.nozzle_based_resize = true;

    CalibrationVfaRequest vfa;
    vfa.requested_end = 200.0;
    vfa.auto_adjust   = false;
    request.vfa       = vfa;

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());
    CHECK(encoded.parameters.at("auto_adjust") == false);

    const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdVfa, encoded.parameters);
    REQUIRE(decoded.ok());
    REQUIRE(decoded.request.vfa.has_value());
    REQUIRE(decoded.request.vfa->auto_adjust.has_value());
    CHECK(*decoded.request.vfa->auto_adjust == false);
}

TEST_CASE("VFA requested end and auto-adjust are independently optional", "[CalibrationRequest]")
{
    CalibrationRequest request         = make_request(kCalibrationIdVfa);
    request.params.mode                = CalibMode::Calib_VFA_Tower;
    request.params.start               = 40.0;
    request.params.end                 = 180.0;
    request.params.step                = 10.0;
    request.params.vfa_layer_height    = 0.2;
    request.params.nozzle_based_resize = false;

    CalibrationVfaRequest vfa;
    vfa.requested_end = 180.0;
    request.vfa       = vfa;

    const CalibrationRequestDecodeResult with_requested_end = roundtrip(request);
    REQUIRE(with_requested_end.request.vfa.has_value());
    CHECK(with_requested_end.request.vfa->requested_end.has_value());
    CHECK_FALSE(with_requested_end.request.vfa->auto_adjust.has_value());

    request.vfa                                           = CalibrationVfaRequest{};
    request.vfa->auto_adjust                              = false;
    const CalibrationRequestDecodeResult with_auto_adjust = roundtrip(request);
    REQUIRE(with_auto_adjust.request.vfa.has_value());
    CHECK_FALSE(with_auto_adjust.request.vfa->requested_end.has_value());
    REQUIRE(with_auto_adjust.request.vfa->auto_adjust.has_value());
    CHECK(*with_auto_adjust.request.vfa->auto_adjust == false);
}

TEST_CASE("VFA auto-adjust true requires the requested end", "[CalibrationRequest]")
{
    CalibrationRequest request         = make_request(kCalibrationIdVfa);
    request.params.mode                = CalibMode::Calib_VFA_Tower;
    request.params.start               = 40.0;
    request.params.end                 = 150.0;
    request.params.step                = 10.0;
    request.params.vfa_layer_height    = 0.2;
    request.params.nozzle_based_resize = true;
    CalibrationVfaRequest vfa;
    vfa.auto_adjust = true;
    request.vfa     = vfa;

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    CHECK(encoded.status == CalibrationRequestStatus::Invalid);
    CHECK_FALSE(encoded.error.empty());
    CHECK(encoded.parameters.empty());

    request.vfa                                       = CalibrationVfaRequest{};
    const CalibrationRequestEncodeResult empty_record = encode_calibration_request(request);
    CHECK(empty_record.status == CalibrationRequestStatus::Invalid);
    CHECK(empty_record.parameters.empty());

    CalibrationRequest base                           = make_request(kCalibrationIdVfa);
    base.params.mode                                  = CalibMode::Calib_VFA_Tower;
    base.params.start                                 = 40.0;
    base.params.end                                   = 150.0;
    base.params.step                                  = 10.0;
    const CalibrationRequestEncodeResult base_encoded = encode_calibration_request(base);
    REQUIRE(base_encoded.ok());
    nlohmann::json parameters                    = base_encoded.parameters;
    parameters["auto_adjust"]                    = true;
    const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdVfa, parameters);
    CHECK(decoded.status == CalibrationRequestStatus::Invalid);
    CHECK_FALSE(decoded.error.empty());
}

TEST_CASE("VFA requested-end and auto-adjust fields reject wrong types", "[CalibrationRequest]")
{
    struct Case
    {
        std::string description;
        std::function<void(nlohmann::json&)> mutate;
    };

    CalibrationRequest base                           = make_request(kCalibrationIdVfa);
    base.params.mode                                  = CalibMode::Calib_VFA_Tower;
    base.params.start                                 = 40.0;
    base.params.end                                   = 150.0;
    base.params.step                                  = 10.0;
    const CalibrationRequestEncodeResult base_encoded = encode_calibration_request(base);
    REQUIRE(base_encoded.ok());

    const std::vector<Case> cases = {
        {"a string requested end", [](nlohmann::json& parameters) { parameters["requested_end"] = "200"; }},
        {"a null requested end", [](nlohmann::json& parameters) { parameters["requested_end"] = nullptr; }},
        {"a number auto-adjust", [](nlohmann::json& parameters) { parameters["auto_adjust"] = 1; }},
        {"a negative requested end", [](nlohmann::json& parameters) { parameters["requested_end"] = -1.0; }},
        {"a non-finite requested end",
         [](nlohmann::json& parameters) { parameters["requested_end"] = std::numeric_limits<double>::quiet_NaN(); }},
    };

    const Case test_case      = GENERATE_REF(Catch::Generators::from_range(cases));
    nlohmann::json parameters = base_encoded.parameters;
    test_case.mutate(parameters);
    const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdVfa, parameters);
    INFO(test_case.description);
    CHECK(decoded.status == CalibrationRequestStatus::Invalid);
    CHECK_FALSE(decoded.error.empty());
    CHECK_FALSE(decoded.request.vfa.has_value());
}

TEST_CASE("VFA fields are rejected on another calibration", "[CalibrationRequest]")
{
    CalibrationRequest request = make_request(kCalibrationIdTemperature);
    request.params.mode        = CalibMode::Calib_Temp_Tower;
    CalibrationVfaRequest vfa;
    vfa.requested_end = 200.0;
    vfa.auto_adjust   = true;
    request.vfa       = vfa;

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    CHECK(encoded.status == CalibrationRequestStatus::Invalid);
    CHECK_FALSE(encoded.error.empty());
    CHECK(encoded.parameters.empty());
}

TEST_CASE("Input shaping frequency requests round-trip both axes and shaper type", "[CalibrationRequest]")
{
    const std::string shaper_type = GENERATE(std::string("MZV"), std::string("EI2"));
    const int test_model          = GENERATE(0, 1);

    CalibrationRequest request = make_request(kCalibrationIdInputShapingFrequency);
    request.params.mode        = CalibMode::Calib_Input_shaping_freq;
    request.params.freqStartX  = 15.5;
    request.params.freqEndX    = 110.25;
    request.params.freqStartY  = 17.5;
    request.params.freqEndY    = 120.5;
    request.params.start       = 0.15;
    request.params.shaper_type = shaper_type;
    request.params.test_model  = test_model;

    const CalibrationRequestDecodeResult decoded = roundtrip(request);
    CHECK_THAT(decoded.request.params.freqStartX, WithinAbs(15.5, 0.0));
    CHECK_THAT(decoded.request.params.freqEndX, WithinAbs(110.25, 0.0));
    CHECK_THAT(decoded.request.params.freqStartY, WithinAbs(17.5, 0.0));
    CHECK_THAT(decoded.request.params.freqEndY, WithinAbs(120.5, 0.0));
    CHECK_THAT(decoded.request.params.start, WithinAbs(0.15, 0.0));
    CHECK(decoded.request.params.shaper_type == request.params.shaper_type);
    CHECK(decoded.request.params.test_model == test_model);
}

TEST_CASE("Input shaping damping requests round-trip", "[CalibrationRequest]")
{
    CalibrationRequest request = make_request(kCalibrationIdInputShapingDamping);
    request.params.mode        = CalibMode::Calib_Input_shaping_damp;
    request.params.freqStartX  = 30.5;
    request.params.freqStartY  = 35.25;
    request.params.start       = 0.05;
    request.params.end         = 0.45;
    request.params.shaper_type = "EI";
    request.params.test_model  = 1;

    const CalibrationRequestDecodeResult decoded = roundtrip(request);
    CHECK_THAT(decoded.request.params.freqStartX, WithinAbs(30.5, 0.0));
    CHECK_THAT(decoded.request.params.freqStartY, WithinAbs(35.25, 0.0));
    CHECK_THAT(decoded.request.params.start, WithinAbs(0.05, 0.0));
    CHECK_THAT(decoded.request.params.end, WithinAbs(0.45, 0.0));
    CHECK(decoded.request.params.shaper_type == "EI");
    CHECK(decoded.request.params.test_model == 1);
}

TEST_CASE("Input shaping accepts every shaper token the GUI and MCP offer", "[CalibrationRequest]")
{
    const std::string token = GENERATE(std::string("Default"), std::string("MZV"), std::string("ZV"), std::string("ZVD"),
                                       std::string("ZVDD"), std::string("ZVDDD"), std::string("EI"), std::string("EI2"),
                                       std::string("2HUMP_EI"), std::string("EI3"), std::string("3HUMP_EI"), std::string("DAA"));
    const CalibMode mode    = GENERATE(CalibMode::Calib_Input_shaping_freq, CalibMode::Calib_Input_shaping_damp);
    const char* id = mode == CalibMode::Calib_Input_shaping_freq ? kCalibrationIdInputShapingFrequency : kCalibrationIdInputShapingDamping;

    CalibrationRequest request = make_request(id);
    request.params.mode        = mode;
    request.params.start       = 0.15;
    request.params.end         = 0.4;
    request.params.shaper_type = token;

    CHECK(is_supported_calibration_shaper_type(token));
    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());
    CHECK(encoded.parameters.at("shaper_type") == token);

    const CalibrationRequestDecodeResult decoded = roundtrip(request);
    CHECK(decoded.request.params.shaper_type == token);
}

TEST_CASE("Input shaping rejects injected and unsupported shaper tokens", "[CalibrationRequest]")
{
    const std::string token = GENERATE(std::string(), std::string("MZV\nG28"), std::string("ZV\r\nM112"), std::string("Default "),
                                       std::string(" mzv"), std::string("mzv"), std::string("MZV;G28"), std::string("Disable"),
                                       std::string("NotAToken"), std::string("MZV\0G28", 7));
    const CalibMode mode    = GENERATE(CalibMode::Calib_Input_shaping_freq, CalibMode::Calib_Input_shaping_damp);
    const char* id = mode == CalibMode::Calib_Input_shaping_freq ? kCalibrationIdInputShapingFrequency : kCalibrationIdInputShapingDamping;

    CalibrationRequest base                           = make_request(id);
    base.params.mode                                  = mode;
    base.params.shaper_type                           = "Default";
    const CalibrationRequestEncodeResult encoded_base = encode_calibration_request(base);
    REQUIRE(encoded_base.ok());

    CHECK_FALSE(is_supported_calibration_shaper_type(token));

    CalibrationRequest injected                  = base;
    injected.params.shaper_type                  = token;
    const CalibrationRequestEncodeResult encoded = encode_calibration_request(injected);
    CHECK(encoded.status == CalibrationRequestStatus::Invalid);
    CHECK_FALSE(encoded.error.empty());
    CHECK(encoded.parameters.empty());

    nlohmann::json parameters                    = encoded_base.parameters;
    parameters["shaper_type"]                    = token;
    const CalibrationRequestDecodeResult decoded = decode_calibration_request(id, parameters);
    CHECK(decoded.status == CalibrationRequestStatus::Invalid);
    CHECK_FALSE(decoded.error.empty());
    CHECK(decoded.request.calibration_id.empty());
}

TEST_CASE("Printer shaper validation follows the firmware flavor", "[CalibrationRequest]")
{
    const DynamicPrintConfig klipper = printer_with_flavor(gcfKlipper);
    const DynamicPrintConfig rrf     = printer_with_flavor(gcfRepRapFirmware);
    const DynamicPrintConfig marlin  = printer_with_flavor(gcfMarlinFirmware);
    const DynamicPrintConfig legacy  = printer_with_flavor(gcfMarlinLegacy);

    for (const char* token : {"Default", "MZV", "ZV", "ZVD", "EI", "2HUMP_EI", "3HUMP_EI"})
        CHECK(is_calibration_shaper_type_supported_for_printer(token, klipper));
    for (const char* token : {"Default", "MZV", "ZVD", "ZVDD", "ZVDDD", "EI2", "EI3", "DAA"})
        CHECK(is_calibration_shaper_type_supported_for_printer(token, rrf));
    CHECK(is_calibration_shaper_type_supported_for_printer("ZV", marlin));
    CHECK(is_calibration_shaper_type_supported_for_printer("Default", legacy));

    CHECK_FALSE(is_calibration_shaper_type_supported_for_printer("DAA", klipper));
    CHECK_FALSE(is_calibration_shaper_type_supported_for_printer("2HUMP_EI", rrf));
    CHECK_FALSE(is_calibration_shaper_type_supported_for_printer("EI3", klipper));
    CHECK_FALSE(is_calibration_shaper_type_supported_for_printer("MZV", marlin));
    CHECK_FALSE(is_calibration_shaper_type_supported_for_printer("ZV", legacy));
    CHECK_FALSE(is_calibration_shaper_type_supported_for_printer("", klipper));

    const DynamicPrintConfig no_flavor;
    CHECK(is_calibration_shaper_type_supported_for_printer("Default", no_flavor));
    CHECK_FALSE(is_calibration_shaper_type_supported_for_printer("MZV", no_flavor));
}

TEST_CASE("RepRapFirmware excludes ZV to match the calibration selector", "[CalibrationRequest]")
{
    const DynamicPrintConfig rrf     = printer_with_flavor(gcfRepRapFirmware);
    const DynamicPrintConfig klipper = printer_with_flavor(gcfKlipper);
    const DynamicPrintConfig marlin  = printer_with_flavor(gcfMarlinFirmware);

    CHECK(is_supported_calibration_shaper_type("ZV"));
    CHECK_FALSE(is_calibration_shaper_type_supported_for_printer("ZV", rrf));
    CHECK(is_calibration_shaper_type_supported_for_printer("ZV", klipper));
    CHECK(is_calibration_shaper_type_supported_for_printer("ZV", marlin));

    // The selector check does not rewrite the token it rejects.
    CalibrationRequest request                   = make_request(kCalibrationIdInputShapingDamping);
    request.params.mode                          = CalibMode::Calib_Input_shaping_damp;
    request.params.shaper_type                   = "ZV";
    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());
    const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdInputShapingDamping, encoded.parameters);
    REQUIRE(decoded.ok());
    CHECK(decoded.request.params.shaper_type == "ZV");
    CHECK_FALSE(is_calibration_shaper_type_supported_for_printer(decoded.request.params.shaper_type, rrf));
}

TEST_CASE("A globally valid shaper is checked against the selected firmware without substitution", "[CalibrationRequest]")
{
    CalibrationRequest request = make_request(kCalibrationIdInputShapingFrequency);
    request.params.mode        = CalibMode::Calib_Input_shaping_freq;
    request.params.shaper_type = "DAA";

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());
    const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdInputShapingFrequency, encoded.parameters);
    REQUIRE(decoded.ok());
    CHECK(decoded.request.params.shaper_type == "DAA");

    const DynamicPrintConfig klipper = printer_with_flavor(gcfKlipper);
    const DynamicPrintConfig rrf     = printer_with_flavor(gcfRepRapFirmware);

    CHECK_FALSE(is_calibration_shaper_type_supported_for_printer(decoded.request.params.shaper_type, klipper));
    CHECK(is_calibration_shaper_type_supported_for_printer(decoded.request.params.shaper_type, rrf));
    CHECK(decoded.request.params.shaper_type == "DAA"); // not replaced with a firmware default
}

TEST_CASE("Cornering requests round-trip every test model", "[CalibrationRequest]")
{
    const int test_model = GENERATE(0, 1, 2);

    CalibrationRequest request = make_request(kCalibrationIdCornering);
    request.params.mode        = CalibMode::Calib_Cornering;
    request.params.start       = 0.05;
    request.params.end         = 0.2;
    request.params.test_model  = test_model;

    const CalibrationRequestDecodeResult decoded = roundtrip(request);
    CHECK_THAT(decoded.request.params.start, WithinAbs(0.05, 0.0));
    CHECK_THAT(decoded.request.params.end, WithinAbs(0.2, 0.0));
    CHECK(decoded.request.params.test_model == test_model);
}

TEST_CASE("Unknown calibration ids are distinguished from invalid requests", "[CalibrationRequest]")
{
    CalibrationRequest request;
    request.calibration_id = "orca.calibration.unknown";
    request.params.mode    = CalibMode::Calib_Temp_Tower;

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    CHECK(encoded.status == CalibrationRequestStatus::UnknownId);
    CHECK_FALSE(encoded.error.empty());

    const CalibrationRequestDecodeResult decoded = decode_calibration_request(request.calibration_id, nlohmann::json::object());
    CHECK(decoded.status == CalibrationRequestStatus::UnknownId);
    CHECK(decoded.request.calibration_id.empty());
    CHECK(decoded.request.params.mode == CalibMode::Calib_None);
}

TEST_CASE("Calibration requests reject an id and mode that do not match", "[CalibrationRequest]")
{
    const auto expect_invalid = [](const CalibrationRequest& request) {
        const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
        CHECK(encoded.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(encoded.error.empty());
        CHECK(encoded.parameters.empty());
    };

    CalibrationRequest temperature_with_pa_mode = make_request(kCalibrationIdTemperature);
    temperature_with_pa_mode.params.mode        = CalibMode::Calib_PA_Pattern;
    expect_invalid(temperature_with_pa_mode);

    CalibrationRequest pressure_advance_with_wrong_mode = make_request(kCalibrationIdPressureAdvance);
    pressure_advance_with_wrong_mode.params.mode        = CalibMode::Calib_Temp_Tower;
    expect_invalid(pressure_advance_with_wrong_mode);

    CalibrationRequest flow_with_wrong_mode = make_request(kCalibrationIdFlowRatio);
    flow_with_wrong_mode.params.mode        = CalibMode::Calib_Temp_Tower;
    expect_invalid(flow_with_wrong_mode);
}

TEST_CASE("Calibration requests reject unsupported enums and bounds", "[CalibrationRequest]")
{
    const auto expect_invalid = [](CalibrationRequest request) {
        const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
        CHECK(encoded.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(encoded.error.empty());
        CHECK(encoded.parameters.empty());
    };

    CalibrationRequest flow      = make_request(kCalibrationIdFlowRatio);
    flow.params.mode             = CalibMode::Calib_Flow_Rate;
    flow.params.filament_id      = 4;
    flow.params.pattern          = ipGrid;
    expect_invalid(flow);

    flow.params.pattern = ipArchimedeanChords;
    flow.params.pass    = 3;
    expect_invalid(flow);

    flow.params.pass        = 1;
    flow.params.filament_id = calibration_recipe_max_slot_index + 1;
    expect_invalid(flow);

    CalibrationRequest temperature = make_request(kCalibrationIdTemperature);
    temperature.params.mode        = CalibMode::Calib_Temp_Tower;
    temperature.params.start       = 230.0;
    temperature.params.end         = 190.0;
    temperature.params.step        = 5.0;
    temperature.params.test_model  = 2;
    expect_invalid(temperature);

    CalibrationRequest cornering = make_request(kCalibrationIdCornering);
    cornering.params.mode        = CalibMode::Calib_Cornering;
    cornering.params.test_model  = 3;
    expect_invalid(cornering);

    CalibrationRequest pressure_advance = make_request(kCalibrationIdPressureAdvance);
    pressure_advance.params.mode        = CalibMode::Calib_PA_Tower;
    pressure_advance.params.start       = std::numeric_limits<double>::quiet_NaN();
    expect_invalid(pressure_advance);

    CalibrationRequest slots = make_request(kCalibrationIdRetraction);
    slots.params.mode        = CalibMode::Calib_Retraction_tower;
    slots.params.filament_id = calibration_recipe_max_slot_index + 1;
    expect_invalid(slots);

    CalibrationRequest shaping = make_request(kCalibrationIdInputShapingFrequency);
    shaping.params.mode        = CalibMode::Calib_Input_shaping_freq;
    shaping.params.shaper_type.assign(calibration_request_max_text_length + 1, 'x');
    expect_invalid(shaping);

    CalibrationRequest lists = make_request(kCalibrationIdPressureAdvance);
    lists.params.mode        = CalibMode::Calib_PA_Pattern;
    lists.params.speeds.assign(calibration_request_max_list_length + 1, 1.0);
    expect_invalid(lists);
}

TEST_CASE("Decoding rejects malformed parameter objects", "[CalibrationRequest]")
{
    struct Case
    {
        std::string description;
        std::function<void(nlohmann::json&)> mutate;
    };

    CalibrationRequest base_request           = make_request(kCalibrationIdTemperature);
    base_request.params.mode                  = CalibMode::Calib_Temp_Tower;
    base_request.params.start                 = 230.0;
    base_request.params.end                   = 190.0;
    base_request.params.step                  = 5.0;
    const CalibrationRequestEncodeResult base = encode_calibration_request(base_request);
    REQUIRE(base.ok());

    const std::vector<Case> cases = {
        {"a missing field", [](nlohmann::json& parameters) { parameters.erase("start"); }},
        {"a string where a number is required", [](nlohmann::json& parameters) { parameters["start"] = "230"; }},
        {"a float where an integer is required", [](nlohmann::json& parameters) { parameters["test_model"] = 1.5; }},
        {"a number where a boolean is required", [](nlohmann::json& parameters) { parameters["nozzle_based_resize"] = 1; }},
        {"a negative slot index", [](nlohmann::json& parameters) { parameters["filament_index"] = -1; }},
        {"a test model outside the schema", [](nlohmann::json& parameters) { parameters["test_model"] = 2; }},
        {"a mode that belongs to another workflow", [](nlohmann::json& parameters) { parameters["mode"] = "max_volumetric"; }},
        {"an unknown member", [](nlohmann::json& parameters) { parameters["unexpected"] = 1; }},
        {"a non-finite number", [](nlohmann::json& parameters) { parameters["start"] = std::numeric_limits<double>::quiet_NaN(); }},
    };

    const Case test_case      = GENERATE_REF(Catch::Generators::from_range(cases));
    nlohmann::json parameters = base.parameters;
    test_case.mutate(parameters);

    const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdTemperature, parameters);
    INFO(test_case.description);
    CHECK(decoded.status == CalibrationRequestStatus::Invalid);
    CHECK_FALSE(decoded.error.empty());
    CHECK(decoded.request.calibration_id.empty());
    CHECK(decoded.request.params.mode == CalibMode::Calib_None);
}

TEST_CASE("Decoding rejects a parameter object that belongs to another calibration", "[CalibrationRequest]")
{
    CalibrationRequest pressure_advance          = make_request(kCalibrationIdPressureAdvance);
    pressure_advance.params.mode                 = CalibMode::Calib_PA_Pattern;
    const CalibrationRequestEncodeResult encoded = encode_calibration_request(pressure_advance);
    REQUIRE(encoded.ok());

    const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdTemperature, encoded.parameters);
    CHECK(decoded.status == CalibrationRequestStatus::Invalid);
    CHECK(decoded.request.calibration_id.empty());
}

TEST_CASE("A payload cannot be decoded as a different workflow with the same fields", "[CalibrationRequest]")
{
    CalibrationRequest max_volumetric            = make_request(kCalibrationIdMaxVolumetric);
    max_volumetric.params.mode                   = CalibMode::Calib_Vol_speed_Tower;
    max_volumetric.params.start                  = 5.0;
    max_volumetric.params.end                    = 20.0;
    max_volumetric.params.step                   = 0.5;
    const CalibrationRequestEncodeResult encoded = encode_calibration_request(max_volumetric);
    REQUIRE(encoded.ok());

    // retraction's payload has the same start/end/step fields; the mode discriminator keeps the two
    // workflows from being substituted for one another.
    const CalibrationRequestDecodeResult decoded = decode_calibration_request(kCalibrationIdRetraction, encoded.parameters);
    CHECK(decoded.status == CalibrationRequestStatus::Invalid);
    CHECK(decoded.request.calibration_id.empty());
    CHECK(decoded.request.params.mode == CalibMode::Calib_None);
}

TEST_CASE("Decoding rejects non-object parameters", "[CalibrationRequest]")
{
    CHECK(decode_calibration_request(kCalibrationIdTemperature, nlohmann::json::array()).status == CalibrationRequestStatus::Invalid);
    CHECK(decode_calibration_request(kCalibrationIdTemperature, nlohmann::json()).status == CalibrationRequestStatus::Invalid);
    CHECK(decode_calibration_request(kCalibrationIdTemperature, nlohmann::json::object()).status == CalibrationRequestStatus::Invalid);
}

TEST_CASE("Untrusted-resume validation accepts normal calibration requests", "[CalibrationRequest]")
{
    std::vector<CalibrationRequest> requests;

    CalibrationRequest pa_line   = ramp_request(kCalibrationIdPressureAdvance, CalibMode::Calib_PA_Line, 0.0, 0.1, 0.002);
    pa_line.params.print_numbers = true;
    requests.push_back(pa_line);
    requests.push_back(pa_pattern_request(2, 2));
    requests.push_back(ramp_request(kCalibrationIdPressureAdvance, CalibMode::Calib_PA_Tower, 0.0, 0.1, 0.002));

    CalibrationRequest temperature         = make_request(kCalibrationIdTemperature);
    temperature.params.mode                = CalibMode::Calib_Temp_Tower;
    temperature.params.start               = 240.0;
    temperature.params.end                 = 185.0;
    temperature.params.step                = 5.0;
    temperature.params.nozzle_based_resize = true;
    requests.push_back(temperature);

    requests.push_back(ramp_request(kCalibrationIdMaxVolumetric, CalibMode::Calib_Vol_speed_Tower, 5.0, 20.0, 0.5));
    requests.push_back(ramp_request(kCalibrationIdRetraction, CalibMode::Calib_Retraction_tower, 0.0, 2.0, 0.1));

    CalibrationRequest vfa         = ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, 40.0, 200.0, 10.0);
    vfa.params.vfa_layer_height    = 0.2;
    vfa.params.nozzle_based_resize = true;
    CalibrationVfaRequest vfa_meta;
    vfa_meta.requested_end = 200.0;
    vfa_meta.auto_adjust   = true;
    vfa.vfa                = vfa_meta;
    requests.push_back(vfa);

    CalibrationRequest flow      = make_request(kCalibrationIdFlowRatio);
    flow.params.mode             = CalibMode::Calib_Flow_Rate;
    flow.params.filament_id      = 2;
    flow.params.extruder_id      = 1;
    requests.push_back(flow);

    CalibrationRequest shaping = make_request(kCalibrationIdInputShapingFrequency);
    shaping.params.mode        = CalibMode::Calib_Input_shaping_freq;
    shaping.params.freqStartX  = 15.0;
    shaping.params.freqEndX    = 110.0;
    shaping.params.freqStartY  = 17.0;
    shaping.params.freqEndY    = 120.0;
    shaping.params.start       = 0.15;
    shaping.params.shaper_type = "EI2";
    requests.push_back(shaping);

    CalibrationRequest damping = make_request(kCalibrationIdInputShapingDamping);
    damping.params.mode        = CalibMode::Calib_Input_shaping_damp;
    damping.params.freqStartX  = 30.0;
    damping.params.freqStartY  = 30.0;
    damping.params.start       = 0.05;
    damping.params.end         = 0.45;
    damping.params.shaper_type = "EI";
    requests.push_back(damping);

    CalibrationRequest cornering = ramp_request(kCalibrationIdCornering, CalibMode::Calib_Cornering, 0.0, 15.0, 0.1);
    cornering.params.test_model  = 0;
    requests.push_back(cornering);

    for (const CalibrationRequest& request : requests) {
        INFO(request.calibration_id);
        const CalibrationRequestEncodeResult encoded   = encode_calibration_request(request);
        const CalibrationResumeValidationResult resume = validate_calibration_request_for_resume(request);
        INFO(resume.error);
        CHECK(encoded.ok());
        CHECK(resume.ok());
    }
}

TEST_CASE("Untrusted-resume validation rejects unsafe saved ranges", "[CalibrationRequest]")
{
    const auto expect_rejected = [](const CalibrationRequest& request, const char* field) {
        // The regular codec still accepts the original manual input; only untrusted resume is stricter.
        const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
        CHECK(encoded.ok());

        const CalibrationResumeValidationResult resume = validate_calibration_request_for_resume(request);
        CHECK(resume.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(resume.error.empty());
        CHECK(resume.error.find(field) != std::string::npos);
    };

    const CalibrationRequest retraction = ramp_request(kCalibrationIdRetraction, CalibMode::Calib_Retraction_tower, 1000000.0, 1000001.0,
                                                       1.0);
    expect_rejected(retraction, "retraction");

    const CalibrationRequest pa = ramp_request(kCalibrationIdPressureAdvance, CalibMode::Calib_PA_Tower, 1000000.0, 1000001.0, 1.0);
    expect_rejected(pa, "pressure advance");

    CalibrationRequest pattern   = pa_pattern_request(1, 1);
    pattern.params.accelerations = {1000.0};
    pattern.params.speeds        = {1000000.0};
    expect_rejected(pattern, "speeds");

    pattern.params.accelerations = {1000000.0};
    pattern.params.speeds        = {100.0};
    expect_rejected(pattern, "accelerations");

    const CalibrationRequest max_volumetric = ramp_request(kCalibrationIdMaxVolumetric, CalibMode::Calib_Vol_speed_Tower, 0.0, 1000000.0,
                                                           1.0);
    expect_rejected(max_volumetric, "max volumetric");

    const CalibrationRequest vfa = ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, 0.0, 1000000.0, 1.0);
    expect_rejected(vfa, "vfa");

    CalibrationRequest vfa_layer_height      = ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, 40.0, 200.0, 10.0);
    vfa_layer_height.params.vfa_layer_height = 1000.0;
    expect_rejected(vfa_layer_height, "vfa layer height");

    CalibrationRequest vfa_requested_end = ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, 40.0, 200.0, 10.0);
    CalibrationVfaRequest vfa_meta;
    vfa_meta.requested_end = 1000000.0;
    vfa_meta.auto_adjust   = true;
    vfa_requested_end.vfa  = vfa_meta;
    expect_rejected(vfa_requested_end, "vfa requested end");

    CalibrationRequest shaping = make_request(kCalibrationIdInputShapingFrequency);
    shaping.params.mode        = CalibMode::Calib_Input_shaping_freq;
    shaping.params.start       = 0.15;
    shaping.params.freqStartX  = 1000000.0;
    shaping.params.freqEndX    = 1000001.0;
    shaping.params.shaper_type = "EI2";
    expect_rejected(shaping, "input shaping freq");

    CalibrationRequest damping = make_request(kCalibrationIdInputShapingDamping);
    damping.params.mode        = CalibMode::Calib_Input_shaping_damp;
    damping.params.freqStartX  = 30.0;
    damping.params.freqStartY  = 30.0;
    damping.params.start       = 2.0;
    damping.params.end         = 0.45;
    damping.params.shaper_type = "EI";
    expect_rejected(damping, "input shaping damping");

    CalibrationRequest cornering = ramp_request(kCalibrationIdCornering, CalibMode::Calib_Cornering, 0.0, 1000000.0, 0.1);
    expect_rejected(cornering, "cornering");
}

TEST_CASE("Untrusted-resume validation bounds VFA bands in G-code float precision", "[CalibrationRequest]")
{
    SECTION("the near-zero step example is rejected")
    {
        const CalibrationRequest vfa = ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, 40.0, 200.0, 1e-20);
        CHECK(encode_calibration_request(vfa).ok());

        const CalibrationResumeValidationResult resume = validate_calibration_request_for_resume(vfa);
        CHECK(resume.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(resume.error.empty());
        CHECK(resume.error.find("vfa") != std::string::npos);
    }

    SECTION("a step that underflows to zero in float is rejected")
    {
        const CalibrationRequest vfa = ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, 40.0, 200.0, 1e-50);
        CHECK(encode_calibration_request(vfa).ok());

        const CalibrationResumeValidationResult resume = validate_calibration_request_for_resume(vfa);
        CHECK(resume.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(resume.error.empty());
        CHECK(resume.error.find("vfa") != std::string::npos);
    }

    SECTION("a non-finite step is rejected")
    {
        const CalibrationRequest vfa                   = ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, 40.0, 200.0,
                                                                      std::numeric_limits<double>::infinity());
        const CalibrationResumeValidationResult resume = validate_calibration_request_for_resume(vfa);
        CHECK(resume.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(resume.error.empty());
    }

    SECTION("the band boundary is accepted at 256 and rejected at 257")
    {
        const double start = 40.0;
        const double step  = 1.0;
        const double last  = start + double(calibration_resume_max_vfa_bands - 1) * step;

        const CalibrationRequest accepted = ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, start, last, step);
        CHECK(validate_calibration_request_for_resume(accepted).ok());

        const CalibrationRequest rejected = ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, start, last + step, step);
        const CalibrationResumeValidationResult resume = validate_calibration_request_for_resume(rejected);
        CHECK(resume.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(resume.error.empty());
        CHECK(resume.error.find("vfa") != std::string::npos);
    }

    SECTION("reasonable existing VFA requests remain accepted")
    {
        for (const double step : {10.0, 5.0, 1.0}) {
            const CalibrationRequest vfa = ramp_request(kCalibrationIdVfa, CalibMode::Calib_VFA_Tower, 40.0, 200.0, step);
            INFO("step " << step);
            CHECK(validate_calibration_request_for_resume(vfa).ok());
        }
    }
}

TEST_CASE("Untrusted-resume validation bounds derived retraction lengths", "[CalibrationRequest]")
{
    SECTION("the 0..99 step 60 example is rejected")
    {
        const CalibrationRequest retraction = ramp_request(kCalibrationIdRetraction, CalibMode::Calib_Retraction_tower, 0.0, 99.0, 60.0);
        // All three inputs are within the strict input cap; only the derived emitted length catches it.
        CHECK(encode_calibration_request(retraction).ok());

        const CalibrationResumeValidationResult resume = validate_calibration_request_for_resume(retraction);
        CHECK(resume.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(resume.error.empty());
        CHECK(resume.error.find("retraction") != std::string::npos);
        CHECK(resume.error.find("120") != std::string::npos);
    }

    SECTION("the derived boundary is accepted at 100 mm and rejected above")
    {
        const CalibrationRequest accepted = ramp_request(kCalibrationIdRetraction, CalibMode::Calib_Retraction_tower, 0.0, 99.0, 2.0);
        CHECK(encode_calibration_request(accepted).ok());
        CHECK(validate_calibration_request_for_resume(accepted).ok());

        const CalibrationRequest rejected = ramp_request(kCalibrationIdRetraction, CalibMode::Calib_Retraction_tower, 0.0, 99.0, 2.01);
        CHECK(encode_calibration_request(rejected).ok());
        const CalibrationResumeValidationResult resume = validate_calibration_request_for_resume(rejected);
        CHECK(resume.status == CalibrationRequestStatus::Invalid);
        CHECK_FALSE(resume.error.empty());
        CHECK(resume.error.find("retraction") != std::string::npos);
    }

    SECTION("normal retraction requests remain accepted")
    {
        const CalibrationRequest normal = ramp_request(kCalibrationIdRetraction, CalibMode::Calib_Retraction_tower, 0.0, 2.0, 0.1);
        CHECK(validate_calibration_request_for_resume(normal).ok());

        const CalibrationRequest wide = ramp_request(kCalibrationIdRetraction, CalibMode::Calib_Retraction_tower, 0.0, 99.0, 1.0);
        CHECK(validate_calibration_request_for_resume(wide).ok());
    }
}

TEST_CASE("The host printer range check reuses check_calib_params", "[CalibrationRequest]")
{
    const DynamicPrintConfig printer = DynamicPrintConfig::full_print_config();

    CalibrationRequest pressure_advance = make_request(kCalibrationIdPressureAdvance);
    pressure_advance.params.mode        = CalibMode::Calib_PA_Tower;
    pressure_advance.params.start       = 0.0;
    pressure_advance.params.end         = 0.05;
    pressure_advance.params.step        = 0.1;
    CHECK(check_calibration_request(pressure_advance, printer) == CalibParamsError::Range);

    pressure_advance.params.end = 0.2;
    CHECK(check_calibration_request(pressure_advance, printer) == CalibParamsError::None);

    CalibrationRequest temperature = make_request(kCalibrationIdTemperature);
    temperature.params.mode        = CalibMode::Calib_Temp_Tower;
    temperature.params.start       = 500.0;
    temperature.params.end         = 500.0;
    CHECK(check_calibration_request(temperature, printer) == CalibParamsError::Range);

    CalibrationRequest flow      = make_request(kCalibrationIdFlowRatio);
    flow.params.mode             = CalibMode::Calib_Flow_Rate;
    flow.params.filament_id      = 4;
    CHECK(check_calibration_request(flow, printer) == CalibParamsError::None);
}

TEST_CASE("A typed request round-trips inside a versioned recipe", "[CalibrationRequest]")
{
    CalibrationRequest request   = make_request(kCalibrationIdPressureAdvance);
    request.params.mode          = CalibMode::Calib_PA_Pattern;
    request.params.start         = 0.0;
    request.params.end           = 0.08;
    request.params.step          = 0.005;
    request.params.accelerations = {500.0, 1000.0};
    request.params.speeds        = {20.0, 40.0};

    const CalibrationRequestEncodeResult encoded = encode_calibration_request(request);
    REQUIRE(encoded.ok());

    CalibrationRecipe recipe;
    recipe.provider                = kCalibrationRequestProvider;
    recipe.calibration_id          = request.calibration_id;
    recipe.context.printer_preset  = "printer";
    recipe.context.process_preset  = "process";
    recipe.context.filament_preset = "filament";
    recipe.parameters              = encoded.parameters;

    const CalibrationRecipeSerializeResult serialized = serialize_calibration_recipe(recipe);
    REQUIRE(serialized.ok());
    const CalibrationRecipeParseResult parsed = parse_calibration_recipe(serialized.json);
    REQUIRE(parsed.ok());

    const CalibrationRequestDecodeResult decoded = decode_calibration_request(parsed.recipe.calibration_id, parsed.recipe.parameters);
    REQUIRE(decoded.ok());
    CHECK(decoded.request.params.mode == CalibMode::Calib_PA_Pattern);
    CHECK_THAT(decoded.request.params.end, WithinAbs(0.08, 0.0));
    check_list(decoded.request.params.accelerations, request.params.accelerations);
}
