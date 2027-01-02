#include <catch2/catch_all.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "catch2/catch_message.hpp"
#include "test_helpers.hpp"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

using namespace Slic3r;
using namespace Slic3r::Test;

// The fan is held off for the first close_fan_the_first_x_layers layers, so an explicit
// fan-off command is emitted.
TEST_CASE("Fan is held off for the initial layers", "[Cooling]")
{
    const std::string gcode = slice({ cube(20) }, {
        { "cooling",                      true },
        { "close_fan_the_first_x_layers", 5 },
    });
    CHECK(gcode.find("M106 S0") != std::string::npos);
}

// The cooling pass resolves and strips its internal speed placeholders; none leak into
// the final G-code.
TEST_CASE("Cooling consumes its internal speed markers", "[Cooling]")
{
    const std::string gcode = slice({ cube(20) }, { { "layer_height", 0.2 } });
    CHECK(gcode.find(";_EXTRUDE_SET_SPEED") == std::string::npos);
}

// A raft prints support interface while the fan is held off, which ignores the interface fan.
TEST_CASE("Cooling consumes the support interface fan markers while the fan is held off", "[Cooling][Regression]")
{
    const std::string gcode = slice({ cube(20) }, {
        { "layer_height",                        0.2 },
        { "enable_support",                      true },
        { "raft_layers",                         3 },
        { "support_material_interface_fan_speed", 50 },
        { "cooling",                             true },
        { "close_fan_the_first_x_layers",        5 },
    });
    REQUIRE(gcode.find(GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, false) + ExtrusionEntity::role_to_string(erSupportMaterialInterface)) !=
            std::string::npos);
    CHECK(gcode.find(";_SUPP_INTERFACE_FAN") == std::string::npos);
}

TEST_CASE("Arc fitting remains active with overhang fan control", "[Cooling][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_arc_fitting",             "enabled" },
        { "enable_overhang_bridge_fan",     true },
        { "enable_overhang_speed",          true },
        { "initial_layer_print_height",     0.2 },
        { "layer_height",                   0.2 },
        { "slow_down_for_layer_cooling",    false },
    });
    config.set_key_value("fan_max_speed", new ConfigOptionFloats{20.0});
    config.set_key_value("fan_min_speed", new ConfigOptionFloats{20.0});
    config.set_key_value("overhang_fan_speed", new ConfigOptionInts{100});
    config.set_key_value("overhang_fan_threshold", new ConfigOptionEnumsGeneric{Overhang_threshold_2_4});
    config.set_key_value("layer_change_gcode", new ConfigOptionString{";TEST_LAYER=[layer_num]"});

    const auto has_arc_after_first_layer = [](const std::string &gcode) {
        std::istringstream input(gcode);
        std::string line;
        size_t layers_seen = 0;
        while (std::getline(input, line)) {
            if (line.rfind(";TEST_LAYER=", 0) == 0)
                ++layers_seen;
            else if (layers_seen > 1 && (line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0))
                return true;
        }
        return false;
    };
    const auto has_arc_with_overhang_fan = [](const std::string &gcode) {
        std::istringstream input(gcode);
        std::string line;
        bool overhang_fan_active = false;
        bool outer_wall = false;
        while (std::getline(input, line)) {
            if (line.rfind("M106 S255", 0) == 0)
                overhang_fan_active = true;
            else if (line.rfind("M106 S0", 0) == 0 || line.rfind("M107", 0) == 0)
                overhang_fan_active = false;
            else if (line.rfind(";TYPE:", 0) == 0)
                outer_wall = line == ";TYPE:Outer wall";
            else if (overhang_fan_active && outer_wall && (line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0))
                return true;
        }
        return false;
    };

    const std::string with_overhang_speed = slice({ make_cylinder(25.0, 10.0, 2.0 * PI / 72.0) }, config);
    CHECK(has_arc_after_first_layer(with_overhang_speed));

    config.set_deserialize_strict({ { "enable_overhang_speed", false } });
    const std::string without_overhang_speed = slice({ make_cylinder(25.0, 10.0, 2.0 * PI / 72.0) }, config);
    CHECK(has_arc_after_first_layer(without_overhang_speed));

    const std::string uniform_overhang_gcode = slice({ make_sphere(50.0, 2.0 * PI / 72.0) }, config);
    CHECK(has_arc_with_overhang_fan(uniform_overhang_gcode));
}

// The fan stays on along the whole wall here, so it is no reason to print the wall in separate moves instead of arcs.
TEST_CASE("An overhanging wall that ends on a support keeps its arcs", "[Cooling][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "enable_arc_fitting",          "enabled" },
        { "enable_overhang_bridge_fan",  true },
        { "enable_overhang_speed",       false },
        { "initial_layer_print_height",  0.2 },
        { "layer_height",                0.2 },
        { "outer_wall_line_width",       0.42 },
        { "overhang_fan_threshold",      "25%" },
        { "seam_gap",                    "0.3" },
        { "seam_position",               "back" },
        { "slow_down_for_layer_cooling", false },
        { "sparse_infill_density",       "0%" },
        { "wall_direction",              "ccw" },
        { "wall_generator",              "classic" },
        { "wall_loops",                  1 },
    });

    // A disc that overhangs the disc below it by most of a line width all around. Only a nub at the back, where the
    // seam is, supports it. The tab on the right has nothing below it, so the wall after it is a path of its own, from
    // the tab to the nub.
    TriangleMesh discs = make_cylinder(10., 1., 2. * PI / 72.);
    TriangleMesh nub   = make_cube(1.5, 5.35, 1.);
    nub.translate(-0.75f, 5.f, 0.f);
    discs.merge(nub);
    TriangleMesh upper = make_cylinder(10.35, 1., 2. * PI / 72.);
    TriangleMesh tab = make_cube(5., 3., 1.);
    tab.translate(8.f, -3.f, 0.f);
    upper.merge(tab);
    upper.translate(0.f, 0.f, 1.f);
    discs.merge(upper);

    std::istringstream input(slice({ discs }, config));
    std::string        line;
    while (std::getline(input, line) && line.rfind(";TYPE:Overhang wall", 0) != 0) {}
    while (std::getline(input, line) && line.rfind(";TYPE:Outer wall", 0) != 0) {}
    REQUIRE(input);
    size_t arcs = 0, lines = 0;
    while (std::getline(input, line) && line.rfind(";TYPE:", 0) != 0 && line.rfind(";LAYER_CHANGE", 0) != 0) {
        const bool extrudes = line.find(" X") != std::string::npos && line.find(" E") != std::string::npos;
        if (extrudes && line.rfind("G1 ", 0) == 0)
            ++lines;
        else if (extrudes && (line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0))
            ++arcs;
    }
    CAPTURE(lines);
    CHECK(arcs > 0);
}

TEST_CASE("Overhang fan transitions do not depend on overhang speed", "[Cooling][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "bridge_speed",                   2.0 },
        { "enable_arc_fitting",             "disabled" },
        { "enable_overhang_bridge_fan",     true },
        { "enable_overhang_speed",          false },
        { "initial_layer_print_height",     0.3 },
        { "inner_wall_speed",              30.0 },
        { "layer_height",                   0.3 },
        { "outer_wall_speed",              30.0 },
        { "overhang_1_4_speed",            "30" },
        { "overhang_2_4_speed",            "29" },
        { "overhang_3_4_speed",             "6" },
        { "overhang_4_4_speed",             "3" },
        { "slow_down_for_layer_cooling",    false },
        { "slowdown_for_curled_perimeters", false },
    });
    config.set_key_value("fan_max_speed", new ConfigOptionFloats{20.0});
    config.set_key_value("fan_min_speed", new ConfigOptionFloats{20.0});
    config.set_key_value("overhang_fan_speed", new ConfigOptionInts{100});
    config.set_key_value("overhang_fan_threshold", new ConfigOptionEnumsGeneric{Overhang_threshold_2_4});
    config.set_key_value("layer_change_gcode", new ConfigOptionString{";TEST_LAYER_Z=[layer_z]"});

    const auto fan_commands = [](const std::string &gcode) {
        std::vector<std::pair<std::string, std::string>> commands;
        std::istringstream input(gcode);
        std::string layer;
        std::string line;
        while (std::getline(input, line)) {
            if (line.rfind(";TEST_LAYER_Z=", 0) == 0)
                layer = line;
            else if (!layer.empty() && (line.rfind("M106", 0) == 0 || line.rfind("M107", 0) == 0))
                commands.emplace_back(layer, line);
        }
        return commands;
    };
    const auto feedrates = [](const std::string &gcode) {
        std::vector<std::string> values;
        std::istringstream input(gcode);
        std::string word;
        while (input >> word)
            if (!word.empty() && word.front() == 'F')
                values.push_back(word);
        return values;
    };

    constexpr double sphere_radius = 50.0; // 100 mm diameter.
    const std::string without_speed_gcode = slice({make_sphere(sphere_radius, PI / 24.0)}, config);
    config.set_deserialize_strict({{"enable_overhang_speed", true}});
    const std::string with_speed_gcode = slice({make_sphere(sphere_radius, PI / 24.0)}, config);

    const auto without_speed_fan = fan_commands(without_speed_gcode);
    const auto with_speed_fan = fan_commands(with_speed_gcode);
    const auto without_speed_feedrates = feedrates(without_speed_gcode);
    const auto with_speed_feedrates = feedrates(with_speed_gcode);

    REQUIRE_FALSE(without_speed_fan.empty());
    REQUIRE(std::any_of(without_speed_fan.begin(), without_speed_fan.end(),
                        [](const auto &command) { return command.second.find("S255") != std::string::npos; }));
    REQUIRE(with_speed_feedrates != without_speed_feedrates);
    CHECK(with_speed_fan == without_speed_fan);
}

// The part cooling fan speed, in percent, at each of `positions` along the front outer wall of `mesh` on the layer at
// `print_z`. Positions are in mm from the left side of the mesh. Not found is -1.
static std::vector<float> front_wall_fan(const TriangleMesh &mesh, const DynamicPrintConfig &config, double print_z,
                                         const std::vector<double> &positions)
{
    Print print;
    Model model;
    init_print({ mesh }, print, model, config);
    GCodeProcessorResult result;
    gcode(print, &result);

    struct Span
    {
        Vec2d from;
        Vec2d to;
        float fan;
    };
    std::vector<Span> spans;
    Vec2d             min_corner = Vec2d::Constant(std::numeric_limits<double>::max());
    for (size_t i = 1; i < result.moves.size(); ++i) {
        const GCodeProcessorResult::MoveVertex &move = result.moves[i];
        if (move.type != EMoveType::Extrude || move.extrusion_role != erExternalPerimeter ||
            std::abs(move.position.z() - print_z) > 0.01)
            continue;
        spans.push_back({ result.moves[i - 1].position.head<2>().cast<double>(), move.position.head<2>().cast<double>(),
                          move.fan_speed });
        min_corner = min_corner.cwiseMin(spans.back().to);
    }

    const double       left = min_corner.x() - 0.5 * config.get_abs_value("outer_wall_line_width");
    std::vector<float> fan(positions.size(), -1.f);
    for (const Span &span : spans) {
        if (std::max(span.from.y(), span.to.y()) > min_corner.y() + 0.01)
            continue;
        const auto [from, to] = std::minmax({ span.from.x() - left, span.to.x() - left });
        for (size_t i = 0; i < positions.size(); ++i)
            if (positions[i] > from && positions[i] < to)
                fan[i] = span.fan;
    }
    return fan;
}

// The fan of a stretch of wall depends on that stretch alone, not on the one printed after it.
TEST_CASE("The overhang fan cools an overhang whichever way its wall is printed", "[Cooling][Regression]")
{
    constexpr float normal_fan   = 20.f;
    constexpr float overhang_fan = 100.f;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "bottom_shell_layers",            0 },
        { "close_fan_the_first_x_layers",   0 },
        { "enable_arc_fitting",             "disabled" },
        { "enable_overhang_bridge_fan",     true },
        { "enable_overhang_speed",          true },
        { "fan_max_speed",                  normal_fan },
        { "fan_min_speed",                  normal_fan },
        { "full_fan_speed_layer",           0 },
        { "initial_layer_print_height",     0.2 },
        { "layer_height",                   0.2 },
        { "outer_wall_line_width",          0.4 },
        { "overhang_fan_speed",             int(overhang_fan) },
        { "overhang_fan_threshold",         "25%" },
        { "reduce_fan_stop_start_freq",     true },
        { "seam_position",                  "back" },
        { "slow_down_for_layer_cooling",    false },
        { "slowdown_for_curled_perimeters", false },
        { "sparse_infill_density",          "0%" },
        { "top_shell_layers",               0 },
        { "wall_generator",                 "classic" },
        { "wall_loops",                     1 },
    });

    // A block 16mm wide whose front face is set back by half the wall's width from x = 5.5 to 9mm, up to z = 1mm. The
    // front wall of the layer above overhangs there.
    TriangleMesh block = make_cube(16., 7.8, 1.);
    block.translate(0.f, 0.2f, 0.f);
    block.merge(make_cube(5.5, 1., 1.));
    TriangleMesh right = make_cube(7., 1., 1.);
    right.translate(9.f, 0.f, 0.f);
    block.merge(right);
    TriangleMesh top = make_cube(16., 8., 1.);
    top.translate(0.f, 0.f, 1.f);
    block.merge(top);

    // Clear of the cuts in the wall, which lie 1.95mm apart from its end at 0.2mm.
    std::vector<double> positions;
    for (int i = 1; i < 32; ++i)
        positions.push_back(0.5 * i + 0.25);
    config.set_deserialize_strict({ { "wall_direction", "ccw" } });
    const std::vector<float> ccw = front_wall_fan(block, config, 1.2, positions);
    config.set_deserialize_strict({ { "wall_direction", "cw" } });
    const std::vector<float> cw = front_wall_fan(block, config, 1.2, positions);

    CHECK(ccw == cw);
    for (size_t i = 0; i < positions.size(); ++i) {
        // Between the overhang and the ends of the wall, the fan may switch anywhere.
        const bool overhang  = positions[i] > 5.5 && positions[i] < 9.;
        const bool supported = positions[i] < 2. || positions[i] > 14.;
        if (!overhang && !supported)
            continue;
        CAPTURE(positions[i]);
        CHECK_THAT(ccw[i], Catch::Matchers::WithinAbs(overhang ? overhang_fan : normal_fan, 0.5));
        CHECK_THAT(cw[i], Catch::Matchers::WithinAbs(overhang ? overhang_fan : normal_fan, 0.5));
    }
}

// Speeds of the extruding moves, in mm/s, in print order.
static std::vector<double> extrusion_speeds(const std::string &gcode, const DynamicPrintConfig &config)
{
    std::vector<double> speeds;
    GCodeReader parser;
    parser.apply_config(config);
    parser.parse_buffer(gcode, [&speeds](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.extruding(self) && line.dist_XY(self) > 0.)
            speeds.push_back(line.new_F(self) / MM_PER_MIN);
    });
    return speeds;
}

// A line that only sets the feed rate takes no time, however the extrusion distances are written.
TEST_CASE("Layer cooling slowdown does not depend on relative extrusion distances", "[Cooling][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        // High enough that the defaults print at their own speeds.
        { "filament_max_volumetric_speed", 100 },
        { "initial_layer_print_height",    0.3 },
        { "layer_height",                  0.3 },
        { "slow_down_for_layer_cooling",   true },
        // Longer than the cube's layers take, so they are slowed down.
        { "slow_down_layer_time",          10 },
        { "slow_down_min_speed",           1 },
    });
    config.set_deserialize_strict({ { "use_relative_e_distances", false } });
    const std::vector<double> absolute = extrusion_speeds(slice({ cube(20) }, config), config);
    config.set_deserialize_strict({ { "use_relative_e_distances", true } });
    const std::vector<double> relative = extrusion_speeds(slice({ cube(20) }, config), config);

    REQUIRE(relative.size() == absolute.size());
    double largest_difference = 0.;
    for (size_t i = 0; i < relative.size(); ++i)
        largest_difference = std::max(largest_difference, std::abs(relative[i] - absolute[i]));
    // Feed rates are written in whole mm/min.
    CHECK_THAT(largest_difference, Catch::Matchers::WithinAbs(0., 1. / MM_PER_MIN));
}

// Per layer: its time as the G-code preview estimates it, with acceleration, and the part cooling fan speed of its first
// extrusion, in percent.
struct EstimatedLayer
{
    double time = 0.;
    float  fan  = -1.f;
};

static std::vector<EstimatedLayer> estimated_layers(const TriangleMesh &mesh, const DynamicPrintConfig &config,
                                                    std::string *gcode_text = nullptr)
{
    Print print;
    Model model;
    init_print({ mesh }, print, model, config);
    GCodeProcessorResult result;
    std::string text = gcode(print, &result);
    if (gcode_text)
        *gcode_text = std::move(text);
    std::vector<EstimatedLayer> layers;
    for (const GCodeProcessorResult::MoveVertex &move : result.moves) {
        if (move.layer_id >= layers.size())
            layers.resize(move.layer_id + 1);
        EstimatedLayer &layer = layers[move.layer_id];
        layer.time += move.time[static_cast<size_t>(PrintEstimatedStatistics::ETimeMode::Normal)];
        if (layer.fan < 0.f && move.type == EMoveType::Extrude)
            layer.fan = move.fan_speed;
    }
    return layers;
}

// Print speeds that a low acceleration never reaches on a small part, so its layers take several times their time at the feed rates.
static DynamicPrintConfig slowly_accelerating_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "filament_max_volumetric_speed",      100 },
        { "initial_layer_print_height",         0.3 },
        { "inner_wall_speed",                   200 },
        { "internal_solid_infill_speed",        200 },
        { "layer_height",                       0.3 },
        { "machine_max_acceleration_extruding", "300,300" },
        { "outer_wall_speed",                   200 },
        { "sparse_infill_speed",                200 },
        { "top_surface_speed",                  200 },
    });
    return config;
}

TEST_CASE("Layer cooling slowdown reaches the minimum layer time with acceleration", "[Cooling]")
{
    // A little longer than most layers of the cube take, so they slow down just a little and still accelerate a lot.
    constexpr double minimum_layer_time = 8.;
    DynamicPrintConfig config = slowly_accelerating_config();
    config.set_deserialize_strict({
        { "slow_down_for_layer_cooling", false },
        { "slow_down_layer_time",        minimum_layer_time },
        { "slow_down_min_speed",         1 },
    });
    const std::vector<EstimatedLayer> unslowed = estimated_layers(cube(10), config);
    config.set_deserialize_strict({ { "slow_down_for_layer_cooling", true } });
    const std::vector<EstimatedLayer> slowed = estimated_layers(cube(10), config);
    REQUIRE(slowed.size() == unslowed.size());

    // Layer 0 holds the start G-code, and the last layer the end G-code.
    const size_t quick = std::count_if(unslowed.begin() + 1, unslowed.end() - 1,
                                       [](const EstimatedLayer &layer) { return layer.time < minimum_layer_time; });
    REQUIRE(quick > 10);
    for (size_t i = 1; i + 1 < slowed.size(); ++i) {
        if (unslowed[i].time < minimum_layer_time) {
            CHECK(slowed[i].time > 0.99 * minimum_layer_time);
            CHECK(slowed[i].time < 1.03 * minimum_layer_time);
        } else
            CHECK_THAT(slowed[i].time, Catch::Matchers::WithinRel(unslowed[i].time, 0.001));
    }
}

TEST_CASE("Fan speed follows the layer time with acceleration", "[Cooling]")
{
    constexpr double full_fan_time    = 2.;
    constexpr double minimum_fan_time = 100.;
    constexpr double full_fan         = 100.;
    constexpr double minimum_fan      = 20.;
    DynamicPrintConfig config = slowly_accelerating_config();
    config.set_deserialize_strict({
        { "close_fan_the_first_x_layers", 0 },
        { "fan_cooling_layer_time",       minimum_fan_time },
        { "fan_max_speed",                full_fan },
        { "fan_min_speed",                minimum_fan },
        { "full_fan_speed_layer",         0 },
        // A pause before the first extrusion of each layer, which counts as in the Preview.
        { "layer_change_gcode",           "G4 S3" },
        { "slow_down_for_layer_cooling",  false },
        { "slow_down_layer_time",         full_fan_time },
    });
    // The low acceleration is the machine limit, or the one the start G-code sets when the layers set none of their own.
    if (GENERATE(false, true))
        config.set_deserialize_strict({
            { "default_acceleration",               0 },
            { "machine_max_acceleration_extruding", "20000,20000" },
            { "machine_start_gcode",                "G90\n  M204 S300 ; indented\nG92 E0" },
        });
    const std::vector<EstimatedLayer> layers = estimated_layers(cube(20), config);
    REQUIRE(layers.size() > 4);
    for (size_t i = 1; i + 1 < layers.size(); ++i) {
        REQUIRE(layers[i].time > full_fan_time);
        REQUIRE(layers[i].time < minimum_fan_time);
        const double t = (layers[i].time - full_fan_time) / (minimum_fan_time - full_fan_time);
        // The cooling rounds the speed down to a whole percent, and M106 takes it in 1/255 steps.
        CHECK_THAT(layers[i].fan, Catch::Matchers::WithinAbs(t * minimum_fan + (1. - t) * full_fan, 1.5));
    }
}

// The speeds of the outer wall extrusions, in mm/s.
static std::vector<double> outer_wall_speeds(const std::string &gcode, const DynamicPrintConfig &config)
{
    std::vector<double> speeds;
    bool outer_wall = false;
    GCodeReader parser;
    parser.apply_config(config);
    parser.parse_buffer(gcode, [&speeds, &outer_wall](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view comment = line.comment();
        if (comment.rfind("TYPE:", 0) == 0)
            outer_wall = comment == "TYPE:Outer wall";
        if (outer_wall && line.extruding(self) && line.dist_XY(self) > 0.)
            speeds.push_back(line.new_F(self) / MM_PER_MIN);
    });
    return speeds;
}

TEST_CASE("Layer cooling slowdown keeps outer walls out of the resonance avoidance range", "[Cooling]")
{
    constexpr double min_speed = 40.;
    constexpr double max_speed = 90.;
    // With inner walls and infill to slow down instead, the outer walls stay at the top of the range. A lone outer
    // wall cannot pass its time on, so it drops to the bottom; its layers are quick, hence the shorter layer time.
    const bool   lone_wall          = GENERATE(false, true);
    const double held_speed         = lone_wall ? min_speed : max_speed;
    const double minimum_layer_time = lone_wall ? 2. : 10.;
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "bottom_shell_layers",           lone_wall ? 0 : 3 },
        { "dont_slow_down_outer_wall",     false },
        { "enable_arc_fitting",            "disabled" },
        { "enable_overhang_speed",         false },
        { "filament_max_volumetric_speed", 100 },
        { "initial_layer_print_height",    0.3 },
        // Below the range, so resonance avoidance leaves it alone.
        { "initial_layer_speed",           30 },
        { "layer_height",                  0.3 },
        { "max_resonance_avoidance_speed", max_speed },
        { "min_resonance_avoidance_speed", min_speed },
        { "outer_wall_speed",              200 },
        { "slow_down_for_layer_cooling",   true },
        { "slow_down_layer_time",          minimum_layer_time },
        { "slow_down_layers",              0 },
        { "slow_down_min_speed",           10 },
        { "sparse_infill_density",         lone_wall ? "0%" : "15%" },
        { "top_shell_layers",              lone_wall ? 0 : 3 },
        { "wall_loops",                    lone_wall ? 1 : 3 },
    });

    // A cone's layers shrink upwards, so the slowdown deepens through the range.
    std::string without_gcode;
    std::string with_gcode;
    config.set_deserialize_strict({ { "resonance_avoidance", false } });
    const std::vector<EstimatedLayer> without = estimated_layers(make_cone(15., 15.), config, &without_gcode);
    config.set_deserialize_strict({ { "resonance_avoidance", true } });
    const std::vector<EstimatedLayer> with = estimated_layers(make_cone(15., 15.), config, &with_gcode);

    std::vector<double> without_in_range;
    std::vector<double> with_in_range;
    bool                held = false;
    for (double speed : outer_wall_speeds(without_gcode, config))
        if (speed > min_speed + 0.5 && speed < max_speed - 0.5)
            without_in_range.push_back(speed);
    for (double speed : outer_wall_speeds(with_gcode, config)) {
        if (speed > min_speed + 0.5 && speed < max_speed - 0.5)
            with_in_range.push_back(speed);
        held |= std::abs(speed - held_speed) < 0.1;
    }
    REQUIRE_FALSE(without_in_range.empty());
    CHECK(with_in_range.empty());
    CHECK(held);

    // No layer gets shorter than the slowdown made it without resonance avoidance, within the slowdown's tolerance.
    REQUIRE(with.size() == without.size());
    for (size_t i = 0; i < with.size(); ++i)
        CHECK(with[i].time > 0.99 * std::min(without[i].time, minimum_layer_time));
}

// Some printers, such as the P3C, have a second auxiliary fan (P10) that has to run with the auxiliary fan (P2).
// sync_auxiliary_fan_to_second_fan gives it the auxiliary fan's speed.
TEST_CASE("The second auxiliary fan follows the auxiliary fan when synchronised", "[Cooling]")
{
    const bool sync = GENERATE(false, true);
    CAPTURE(sync);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "auxiliary_fan", 1 },
        { "additional_cooling_fan_speed", "70" },
        { "sync_auxiliary_fan_to_second_fan", sync },
    });
    std::istringstream gcode(slice({ cube(10) }, config));
    std::vector<std::string> auxiliary, second;
    for (std::string line; std::getline(gcode, line);) {
        if (line.rfind("M106 P2 S", 0) == 0)
            auxiliary.push_back(line.substr(8, line.find_first_of(" ;", 9) - 8));
        else if (line.rfind("M106 P10 S", 0) == 0)
            second.push_back(line.substr(9, line.find_first_of(" ;", 10) - 9));
    }
    REQUIRE_FALSE(auxiliary.empty());
    if (sync)
        CHECK(second == auxiliary);
    else
        CHECK(second.empty());
}


TEST_CASE("Cooling follows indented custom tool changes", "[Cooling][Regression]")
{
    const std::string indentation = GENERATE(as<std::string>{}, "", "    ", "\t ");
    CAPTURE(indentation);
    DynamicPrintConfig config = multifilament_config(2, {
        { "single_extruder_multi_material", 1 },
        { "enable_prime_tower",             0 },
        { "purge_in_prime_tower",           0 },
        { "gcode_flavor",                   "klipper" },
        { "skirt_loops",                    0 },
        { "brim_type",                      "no_brim" },
        { "close_fan_the_first_x_layers",   "0,0" },
        { "full_fan_speed_layer",           "0,0" },
        { "fan_min_speed",                  "100,40" },
        { "fan_max_speed",                  "100,40" },
        { "slow_down_for_layer_cooling",    "0,0" },
        { "enable_overhang_bridge_fan",     "0,0" },
        { "fan_speedup_time",               0. },
        { "fan_kickstart",                  0. },
        { "part_cooling_fan_min_pwm",       0 },
        { "change_filament_gcode",          indentation + "T[next_extruder] S1 L0 D0\n" },
    });
    // Give both filaments their own configuration column, as real project presets do.
    // Otherwise the default column mapping resolves filament 2 to filament 1's fan settings.
    config.set_key_value("filament_self_index", new ConfigOptionInts{1, 2});
    config.set_key_value("filament_extruder_variant", new ConfigOptionStrings{"Direct Drive Standard", "Direct Drive Standard"});
    std::vector<TriangleMesh> boxes;
    for (int i = 0; i < 2; ++i) {
        TriangleMesh box = make_cube(10., 10., 3.);
        box.translate(20.f * (i + 1), 20.f, 0.f);
        boxes.push_back(std::move(box));
    }
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides =
        { { { "extruder", 1 } }, { { "extruder", 2 } } };
    Print print;
    Model model;
    init_print(std::move(boxes), print, model, config, &overrides, /*arrange=*/false);
    const std::string text = Slic3r::Test::gcode(print);

    // Inspect the actual commands, including the indented T lines, independently of CoolingBuffer.
    std::istringstream input(text);
    std::vector<std::set<int>> outer_wall_fans(2);
    std::set<int> custom_tools;
    int tool = -1, fan = -1;
    size_t layer = 0;
    bool outer_wall = false;
    for (std::string line; std::getline(input, line);) {
        if (line.rfind("; CONFIG_BLOCK_START", 0) == 0)
            break;
        const bool custom_tool = line.rfind(indentation + "T0 S1 L0 D0", 0) == 0 ||
                                 line.rfind(indentation + "T1 S1 L0 D0", 0) == 0;
        line.erase(0, line.find_first_not_of(" \t"));
        if (line.rfind(";LAYER_CHANGE", 0) == 0) {
            ++layer;
            outer_wall = false;
        } else if (line.size() >= 2 && line[0] == 'T' && (line[1] == '0' || line[1] == '1')) {
            tool = line[1] - '0';
            if (custom_tool)
                custom_tools.insert(tool);
        } else if (line.rfind("M106 S", 0) == 0) {
            fan = std::stoi(line.substr(6));
        } else if (line.rfind("M107", 0) == 0) {
            fan = 0;
        } else if (line.rfind(";TYPE:", 0) == 0) {
            outer_wall = line == ";TYPE:Outer wall";
        } else if (layer > 2 && outer_wall && tool >= 0 && line.rfind("G1 ", 0) == 0 &&
                   line.find(" E") != std::string::npos &&
                   (line.find(" X") != std::string::npos || line.find(" Y") != std::string::npos)) {
            outer_wall_fans[tool].insert(fan);
        }
    }
    REQUIRE(custom_tools == std::set<int>{ 0, 1 });
    REQUIRE_FALSE(outer_wall_fans[0].empty());
    REQUIRE_FALSE(outer_wall_fans[1].empty());
    CHECK(outer_wall_fans[0] == std::set<int>{ 255 });
    CHECK(outer_wall_fans[1] == std::set<int>{ 102 });
}
