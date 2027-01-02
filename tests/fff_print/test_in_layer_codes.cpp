#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <Eigen/Geometry>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <initializer_list>
#include <iterator>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include "libslic3r/BeltTransform.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/CustomGCode.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;
using Catch::Matchers::WithinAbs;

namespace {

const double code_z = 1.0; // the fifth layer
// Parks the nozzle away from the print, as a macro may.
const std::string mark = "M117 inside";
const std::string parking_code = mark + "\nG1 X5 Y5 Z30 F6000\n";

DynamicPrintConfig in_layer_config(unsigned int filaments, std::initializer_list<ConfigBase::SetDeserializeItem> extra = {})
{
    DynamicPrintConfig config = multifilament_config(filaments, {
        { "layer_height", 0.2 }, { "initial_layer_print_height", 0.2 }, { "layer_change_gcode", "G92 E0\n" },
        { "enable_prime_tower", false }, { "wall_loops", 2 }, { "sparse_infill_density", "15%" },
        { "top_shell_layers", 1 }, { "bottom_shell_layers", 1 }, { "skirt_loops", 0 }, { "brim_type", "no_brim" },
    });
    config.set_deserialize_strict(extra);
    return config;
}

// An extrusion of a layer, or the line that has the mark.
struct LayerStep
{
    bool        is_mark;
    std::string role;
    unsigned    tool;
    Vec2d       from;
    Vec2d       to;
    double      z;
    double      e;
    double      length;

    // What the length of CustomGCode::LayerPosition counts.
    bool   printed() const { return ! is_mark && role != "Prime tower" && role != "Custom"; }
};

// The way in XY, which follows the curve of an arc.
double xy_length(const Vec2d &from, const Vec2d &to, const GCodeReader::GCodeLine &line)
{
    if (! line.has_i() && ! line.has_j())
        return (to - from).norm();
    const Vec2d center = from + Vec2d(line.has_i() ? line.i() : 0., line.has_j() ? line.j() : 0.);
    const Vec2d a      = from - center;
    const Vec2d b      = to - center;
    const double sign  = line.cmd() == "G3" ? 1. : -1.;
    double angle = sign * std::atan2(a.x() * b.y() - a.y() * b.x(), a.dot(b));
    if (angle <= 0.)
        angle += 2. * PI;
    return angle * a.norm();
}

std::vector<LayerStep> layer_steps(const Print &print, const std::string &gcode, double print_z)
{
    std::vector<LayerStep> steps;
    GCodeReader       reader;
    reader.apply_config(print.config());
    std::string       role;
    unsigned          tool     = 0;
    bool              in_layer = false;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view comment = line.comment();
        if (comment.substr(0, 2) == "Z:")
            in_layer = std::abs(std::atof(std::string(comment.substr(2)).c_str()) - print_z) < 1e-3;
        else if (comment.substr(0, 5) == "TYPE:")
            role = comment.substr(5);
        else if (line.cmd().size() == 2 && line.cmd().front() == 'T')
            tool = line.cmd().back() - '0';
        const Vec2d from(self.x(), self.y());
        if (in_layer && line.raw().substr(0, mark.size()) == mark)
            steps.push_back({ true, role, tool, from, from, self.z(), 0., 0. });
        else if (in_layer && line.extruding(self) && line.dist_XY(self) > 0.f) {
            const Vec2d to(line.new_X(self), line.new_Y(self));
            steps.push_back({ false, role, tool, from, to, line.new_Z(self), line.dist_E(self), xy_length(from, to, line) });
        }
    });
    return steps;
}

std::vector<LayerStep> printed_steps(const std::vector<LayerStep> &steps)
{
    std::vector<LayerStep> printed;
    std::copy_if(steps.begin(), steps.end(), std::back_inserter(printed), [](const LayerStep &step) { return step.printed(); });
    return printed;
}

double length_of(const std::vector<LayerStep> &steps, size_t count)
{
    double length = 0.;
    for (size_t i = 0; i < count; ++ i)
        length += steps[i].length;
    return length;
}

double filament_of(const std::vector<LayerStep> &steps)
{
    double e = 0.;
    for (const LayerStep &step : steps)
        e += step.e;
    return e;
}

// The place before the extrusion `index`, or after the last one.
CustomGCode::LayerPosition place_before(const std::vector<LayerStep> &steps, size_t index)
{
    const Vec2d point = index < steps.size() ? steps[index].from : steps.back().to;
    return { length_of(steps, index), point.x(), point.y() };
}

struct Slice
{
    Print       print;
    Model       model;
    std::string gcode;

    Slice(const DynamicPrintConfig &config, TriangleMesh mesh = cube(20))
    {
        init_print({ std::move(mesh) }, print, model, config);
        print.apply(model, config);
        gcode = Test::gcode(print);
    }
    void set_codes(std::vector<CustomGCode::Item> codes, const DynamicPrintConfig &config)
    {
        CustomGCode::Info &info = model.plates_custom_gcodes[model.curr_plate_index];
        info.mode   = CustomGCode::MultiAsSingle; // a plate of one filament, as the sliders store it
        info.gcodes = std::move(codes);
        print.apply(model, config);
        // A one-filament plate loses its prime tower on the first apply().
        print.apply(model, config);
        REQUIRE(print.validate().string.empty());
        gcode = Test::gcode(print);
    }
    std::vector<LayerStep> layer(double print_z) const { return layer_steps(print, gcode, print_z); }
};

size_t count_of(const std::string &text, const std::string &token)
{
    size_t count = 0;
    for (size_t pos = text.find(token); pos != std::string::npos; pos = text.find(token, pos + token.size()))
        ++ count;
    return count;
}

// The mark stands at the place, and the layer around it prints as without the code.
void check_code_at(const std::vector<LayerStep> &layer, const CustomGCode::LayerPosition &place, const std::vector<LayerStep> &without_code)
{
    const auto code = std::find_if(layer.begin(), layer.end(), [](const LayerStep &step) { return step.is_mark; });
    REQUIRE(code != layer.end());
    const std::vector<LayerStep> before = printed_steps({ layer.begin(), code });
    const std::vector<LayerStep> after  = printed_steps({ code, layer.end() });
    CHECK_THAT(length_of(before, before.size()), WithinAbs(place.length, 0.02));
    if (! after.empty()) {
        CHECK_THAT(after.front().from.x(), WithinAbs(place.x, 0.002));
        CHECK_THAT(after.front().from.y(), WithinAbs(place.y, 0.002));
    }
    const std::vector<LayerStep> printed = printed_steps(layer);
    CHECK_THAT(length_of(printed, printed.size()), WithinAbs(length_of(without_code, without_code.size()), 0.02));
    CHECK_THAT(filament_of(printed), WithinAbs(filament_of(without_code), 0.002));
    for (const LayerStep &step : printed)
        if (std::abs(step.z - code_z) > 1e-3)
            FAIL_CHECK("printed at a height of " << step.z);
}

} // namespace

TEST_CASE("A code inside a layer runs after the move it was placed on", "[InLayerCodes]")
{
    const CustomGCode::Type type = GENERATE(CustomGCode::PausePrint, CustomGCode::Custom, CustomGCode::Template);
    // How much of the layer is printed before the code: nothing, a part, all.
    const double part = GENERATE(0., 0.2, 0.7, 1.);
    CAPTURE(type, part);
    const DynamicPrintConfig config = in_layer_config(1, { { "machine_pause_gcode", mark }, { "template_custom_gcode", mark } });
    Slice slice(config);
    const std::vector<LayerStep> without_code = printed_steps(slice.layer(code_z));
    REQUIRE(without_code.size() > 20);

    const CustomGCode::LayerPosition place = place_before(without_code, size_t(part * without_code.size()));
    slice.set_codes({ { code_z, type, 1, "", type == CustomGCode::Custom ? parking_code : "", place } }, config);
    CHECK(count_of(slice.gcode, "\n" + mark) == 1);
    check_code_at(slice.layer(code_z), place, without_code);
    CHECK(printed_steps(slice.layer(code_z)).size() == without_code.size());
}

TEST_CASE("A code inside a layer cuts the extrusion it falls on", "[InLayerCodes]")
{
    const DynamicPrintConfig config = in_layer_config(1);
    Slice slice(config);
    const std::vector<LayerStep> without_code = printed_steps(slice.layer(code_z));
    const auto longest = std::max_element(without_code.begin(), without_code.end(),
        [](const LayerStep &a, const LayerStep &b) { return a.length < b.length; });
    REQUIRE(longest->length > 5.);
    const Vec2d middle = 0.5 * (longest->from + longest->to);
    const CustomGCode::LayerPosition place { length_of(without_code, longest - without_code.begin()) + 0.5 * longest->length, middle.x(), middle.y() };

    slice.set_codes({ { code_z, CustomGCode::Custom, 1, "", parking_code, place } }, config);
    const std::vector<LayerStep> layer = slice.layer(code_z);
    check_code_at(layer, place, without_code);
    CHECK(printed_steps(layer).size() == without_code.size() + 1);
}

TEST_CASE("Codes inside a layer run where they were placed when others were added since", "[InLayerCodes]")
{
    const DynamicPrintConfig config = in_layer_config(1);
    Slice slice(config);
    const std::vector<LayerStep> without_code = printed_steps(slice.layer(code_z));
    const CustomGCode::Item first { code_z, CustomGCode::Custom, 1, "", "M117 first\nG1 X5 Y5 Z30 F6000\n",
                                    place_before(without_code, without_code.size() / 3) };
    slice.set_codes({ first }, config);
    const std::vector<LayerStep> with_first = printed_steps(slice.layer(code_z));
    const CustomGCode::LayerPosition second = place_before(with_first, 2 * with_first.size() / 3);
    slice.set_codes({ { code_z, CustomGCode::Custom, 1, "", parking_code, second }, first }, config);
    CHECK(slice.gcode.find("M117 first\n") < slice.gcode.find(mark + "\n"));
    check_code_at(slice.layer(code_z), second, without_code);
}

TEST_CASE("A code inside a layer whose point is gone runs at its length", "[InLayerCodes]")
{
    // A cut has to leave the arcs of a cylinder right too.
    const bool arcs = GENERATE(false, true);
    CAPTURE(arcs);
    const DynamicPrintConfig config = in_layer_config(1, { { "enable_arc_fitting", arcs } });
    Slice slice(config, make_cylinder(10., 10.));
    const std::vector<LayerStep> without_code = printed_steps(slice.layer(code_z));
    const double length = 0.4 * length_of(without_code, without_code.size());
    slice.set_codes({ { code_z, CustomGCode::Custom, 1, "", parking_code, CustomGCode::LayerPosition{ length, 3., 3. } } }, config);
    const std::vector<LayerStep> layer = slice.layer(code_z);
    const auto code = std::find_if(layer.begin(), layer.end(), [](const LayerStep &step) { return step.is_mark; });
    REQUIRE(code != layer.end());
    const std::vector<LayerStep> before = printed_steps({ layer.begin(), code });
    CHECK_THAT(length_of(before, before.size()), WithinAbs(length, 1.));
    CHECK_THAT(filament_of(printed_steps(layer)), WithinAbs(filament_of(without_code), 0.002));
}

TEST_CASE("A code inside a layer that is gone runs inside the next one", "[InLayerCodes]")
{
    const DynamicPrintConfig config = in_layer_config(2);
    Slice slice(config);
    const std::vector<LayerStep> without_code = printed_steps(slice.layer(code_z));
    const CustomGCode::LayerPosition first  = place_before(without_code, without_code.size() / 3);
    const CustomGCode::LayerPosition second = place_before(without_code, 2 * without_code.size() / 3);
    // Neither height has a layer, and the one of the later code is lower.
    slice.set_codes({ { code_z - 0.15, CustomGCode::ToolChange, 2, "", "", second }, { code_z - 0.05, CustomGCode::Custom, 1, "", parking_code, first },
                      { 100., CustomGCode::Custom, 1, "", "M117 above\n", first } }, config);
    CHECK(slice.gcode.find("M117 above\n") == std::string::npos);
    CHECK(count_of(slice.gcode, "\n" + mark) == 1);
    const std::vector<LayerStep> layer = slice.layer(code_z);
    check_code_at(layer, first, without_code);
    const std::vector<LayerStep> printed = printed_steps(layer);
    const auto change = std::find_if(printed.begin(), printed.end(), [](const LayerStep &step) { return step.tool == 1; });
    CHECK_THAT(length_of(printed, change - printed.begin()), WithinAbs(second.length, 0.02));
    CHECK(std::all_of(change, printed.end(), [](const LayerStep &step) { return step.tool == 1; }));
}

TEST_CASE("The layers of a Z contoured print are known by their print Z", "[InLayerCodes]")
{
    const DynamicPrintConfig config = in_layer_config(1, { { "zaa_enabled", true } });
    Slice slice(config, make_sphere(5., PI / 60.));
    GCodeProcessorResult result;
    slice.gcode = Test::gcode(slice.print, &result);
    std::vector<double> print_zs;
    for (const Layer *layer : slice.print.objects().front()->layers())
        print_zs.emplace_back(float(layer->print_z));
    const std::vector<double> layer_zs = result.layer_print_zs();
    REQUIRE(layer_zs.size() == print_zs.size());
    for (size_t i = 0; i < layer_zs.size(); ++ i)
        CHECK_THAT(layer_zs[i], WithinAbs(print_zs[i], 1e-4));
    // The top layer does not end at its print Z.
    const auto last = std::find_if(result.moves.rbegin(), result.moves.rend(),
        [](const GCodeProcessorResult::MoveVertex &move) { return move.type == EMoveType::Extrude; });
    REQUIRE(last != result.moves.rend());
    CHECK(std::abs(last->position.z() - layer_zs.back()) > CustomGCode::SameLayerDistance);
}

TEST_CASE("A code inside a layer of a belt print runs at its place in the slicer's coordinates", "[InLayerCodes][belt]")
{
    const DynamicPrintConfig config = in_layer_config(1, {
        { "belt_printer", 1 }, { "belt_slice_rotation", "x" }, { "belt_slice_rotation_angle", 45 },
        { "gcode_remap_x", "rev_x" }, { "gcode_remap_y", "pos_z" }, { "gcode_remap_z", "pos_y" }, { "z_hop", 0 },
    });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    // The first plate, and one in the second row.
    const Vec3d plate_origin = GENERATE(Vec3d(0., 0., 0.), Vec3d(240., -240., 0.));
    CAPTURE(plate_origin.y());
    for (ModelInstance *instance : model.objects.front()->instances)
        instance->set_offset(instance->get_offset() + plate_origin);
    print.set_plate_origin(plate_origin);
    print.apply(model, config);

    // The extrusions of a layer as the preview measures them, and how many of them come before the code.
    struct Steps { std::vector<std::pair<Vec2d, Vec2d>> lines; size_t before_code { size_t(-1) }; double upright_length { 0. }; double z { 0. }; };
    const auto steps_of = [&](const GCodeProcessorResult &result, unsigned int layer) {
        const Transform3d to_upright = BeltTransformPipeline::build_gcode_back_transform(print.config()) *
            Eigen::Translation3d(- plate_origin - Vec3d(0., 0., result.belt_z_origin));
        const Transform3d to_slicer  = BeltTransformPipeline::build_forward_transform(print.config()) * to_upright;
        Steps steps;
        steps.z = result.layer_zs[layer];
        for (size_t i = 1; i < result.moves.size(); ++ i) {
            const GCodeProcessorResult::MoveVertex &move = result.moves[i];
            if (move.layer_id != layer)
                continue;
            if (move.type == EMoveType::Custom_GCode)
                steps.before_code = steps.lines.size();
            const Vec3d from = result.moves[i - 1].position.cast<double>();
            const Vec3d to   = move.position.cast<double>();
            if (move.type != EMoveType::Extrude || move.extrusion_role == erCustom || from == to)
                continue;
            steps.lines.emplace_back((to_slicer * from).head<2>(), (to_slicer * to).head<2>());
            steps.upright_length += (to_upright * to - to_upright * from).head<2>().norm();
            CHECK_THAT((to_slicer * to).z(), WithinAbs(steps.z, 0.01));
        }
        return steps;
    };
    const auto length_of_lines = [](const Steps &steps, size_t count) {
        double length = 0.;
        for (size_t i = 0; i < count; ++ i)
            length += (steps.lines[i].second - steps.lines[i].first).norm();
        return length;
    };

    GCodeProcessorResult result;
    Test::gcode(print, &result);
    const unsigned int layer = 60;
    REQUIRE(result.layer_zs.size() > layer + 1);
    const Steps  without_code = steps_of(result, layer);
    const size_t index        = without_code.lines.size() / 2;
    REQUIRE(index > 5);
    const CustomGCode::LayerPosition place { length_of_lines(without_code, index), without_code.lines[index].first.x(), without_code.lines[index].first.y() };
    CHECK(std::abs(length_of_lines(without_code, without_code.lines.size()) - without_code.upright_length) > 1.);

    CustomGCode::Info &info = model.plates_custom_gcodes[model.curr_plate_index];
    info.mode   = CustomGCode::MultiAsSingle;
    info.gcodes = { { without_code.z, CustomGCode::Custom, 1, "", mark + "\n", place } };
    print.apply(model, config);
    GCodeProcessorResult result_with_code;
    CHECK(count_of(Test::gcode(print, &result_with_code), "\n" + mark) == 1);
    const Steps with_code = steps_of(result_with_code, layer);
    REQUIRE(with_code.before_code < with_code.lines.size());
    CHECK_THAT(length_of_lines(with_code, with_code.before_code), WithinAbs(place.length, 0.05));
    CHECK_THAT(with_code.lines[with_code.before_code].first.x(), WithinAbs(place.x, 0.01));
    CHECK_THAT(with_code.lines[with_code.before_code].first.y(), WithinAbs(place.y, 0.01));
}

TEST_CASE("A filament change inside a layer lasts until the next one", "[InLayerCodes]")
{
    const std::string tower = GENERATE("", "type1", "type2");
    const bool        back  = GENERATE(false, true);
    CAPTURE(tower, back);
    const DynamicPrintConfig config = in_layer_config(2, {
        { "enable_prime_tower", ! tower.empty() }, { "wipe_tower_type", tower.empty() ? "type1" : tower },
        { "wipe_tower_x", 30 }, { "wipe_tower_y", 30 }, { "purge_in_prime_tower", true }, { "single_extruder_multi_material", true },
    });
    Slice slice(config);
    const std::vector<LayerStep> without_code = printed_steps(slice.layer(code_z));
    const CustomGCode::LayerPosition there = place_before(without_code, without_code.size() / 3);
    std::vector<CustomGCode::Item> codes { { code_z, CustomGCode::ToolChange, 2, "", "", there } };
    if (back)
        codes.push_back({ code_z, CustomGCode::ToolChange, 1, "", "", place_before(without_code, 2 * without_code.size() / 3) });
    slice.set_codes(codes, config);

    const std::vector<LayerStep> layer   = slice.layer(code_z);
    const std::vector<LayerStep> printed = printed_steps(layer);
    std::vector<unsigned>   tools;
    std::vector<size_t>     changes;
    for (size_t i = 0; i < printed.size(); ++ i)
        if (tools.empty() || tools.back() != printed[i].tool) {
            tools.push_back(printed[i].tool);
            changes.push_back(i);
        }
    REQUIRE(tools == (back ? std::vector<unsigned>{ 0, 1, 0 } : std::vector<unsigned>{ 0, 1 }));
    for (size_t i = 0; i < codes.size(); ++ i) {
        CHECK_THAT(length_of(printed, changes[i + 1]), WithinAbs(codes[i].position->length, 0.02));
        CHECK_THAT(printed[changes[i + 1]].from.x(), WithinAbs(codes[i].position->x, 0.002));
        CHECK_THAT(printed[changes[i + 1]].from.y(), WithinAbs(codes[i].position->y, 0.002));
    }
    CHECK_THAT(length_of(printed, printed.size()), WithinAbs(length_of(without_code, without_code.size()), 0.02));

    // The layers around it print with one filament.
    const std::vector<LayerStep> below = printed_steps(slice.layer(code_z - 0.2));
    const std::vector<LayerStep> above = printed_steps(slice.layer(code_z + 0.2));
    REQUIRE_FALSE(below.empty());
    REQUIRE_FALSE(above.empty());
    CHECK(std::all_of(below.begin(), below.end(), [](const LayerStep &step) { return step.tool == 0; }));
    CHECK(std::all_of(above.begin(), above.end(), [back](const LayerStep &step) { return step.tool == (back ? 0 : 1); }));

    // Each change purges on the tower before the filament prints.
    const auto on_tower = [](const LayerStep &step) { return step.role == "Prime tower"; };
    CHECK(std::any_of(layer.begin(), layer.end(), on_tower) == ! tower.empty());
    for (size_t i = 1; i < layer.size() && ! tower.empty(); ++ i)
        if (layer[i].tool != layer[i - 1].tool)
            CHECK(on_tower(layer[i]));
}

TEST_CASE("A filament change inside a layer of several filaments waits for the next layer", "[InLayerCodes]")
{
    // The prime tower's own filament prints on each of its layers.
    const DynamicPrintConfig config = in_layer_config(2, {
        { "enable_prime_tower", true }, { "wipe_tower_filament", 2 }, { "wipe_tower_x", 30 }, { "wipe_tower_y", 30 },
    });
    Slice slice(config);
    const std::vector<LayerStep> without_code = printed_steps(slice.layer(code_z));
    slice.set_codes({ { code_z, CustomGCode::ToolChange, 2, "", "", place_before(without_code, without_code.size() / 2) } }, config);
    const std::vector<LayerStep> layer = printed_steps(slice.layer(code_z));
    const std::vector<LayerStep> above = printed_steps(slice.layer(code_z + 0.2));
    REQUIRE_FALSE(layer.empty());
    REQUIRE_FALSE(above.empty());
    CHECK(std::all_of(layer.begin(), layer.end(), [](const LayerStep &step) { return step.tool == 0; }));
    CHECK(std::all_of(above.begin(), above.end(), [](const LayerStep &step) { return step.tool == 1; }));
}

// Support on "Default" follows the object's filament, which a filament change can take off the layer, or bring
// in only part of the way through it. Support left on a filament the layer does not start with is not printed.
TEST_CASE("Default support prints in full on a layer whose filament was changed", "[InLayerCodes][SupportFilament]")
{
    const std::string filament_types = GENERATE("PLA;PLA", "PLA;PETG");
    const bool        back_in_layer  = GENERATE(false, true);
    CAPTURE(filament_types, back_in_layer);
    const DynamicPrintConfig config = in_layer_config(2, {
        { "filament_type", filament_types }, { "enable_support", true }, { "support_type", "normal(auto)" },
        { "support_filament", 0 }, { "support_interface_filament", 0 }, { "independent_support_layer_height", false },
    });
    // A 10 x 10 mm stem under a plate that overhangs it by 10 mm on every side.
    TriangleMesh mesh  = make_cube(10., 10., 4.);
    TriangleMesh plate = make_cube(30., 30., 1.);
    plate.translate(-10.f, -10.f, 4.f);
    mesh.merge(plate);
    Slice slice(config, std::move(mesh));
    const auto support_of = [](const std::vector<LayerStep> &steps) {
        std::vector<LayerStep> support;
        std::copy_if(steps.begin(), steps.end(), std::back_inserter(support), [](const LayerStep &step) { return step.role == "Support"; });
        return support;
    };
    const std::vector<LayerStep> without_code = printed_steps(slice.layer(code_z));
    const double                 support      = filament_of(support_of(without_code));
    REQUIRE(support > 0.);

    std::vector<CustomGCode::Item> codes { { 0.4, CustomGCode::ToolChange, 2, "", "" } };
    if (back_in_layer)
        codes.push_back({ code_z, CustomGCode::ToolChange, 1, "", "", place_before(without_code, without_code.size() / 2) });
    slice.print.set_check_multi_filaments_material_compatibility(false);
    slice.set_codes(codes, config);
    CHECK_THAT(filament_of(support_of(slice.layer(code_z))), WithinAbs(support, 0.01));
}

TEST_CASE("Excluding an object does not skip a code inside its layer", "[InLayerCodes]")
{
    const auto [flavor, start, end] = GENERATE(table<std::string, std::string, std::string>({
        { "klipper", "EXCLUDE_OBJECT_START", "EXCLUDE_OBJECT_END" },
        { "marlin2", "M486 S0", "M486 S-1" },
    }));
    CAPTURE(flavor);
    const DynamicPrintConfig config = in_layer_config(1, { { "gcode_flavor", flavor }, { "exclude_object", true } });
    Slice slice(config);
    const std::vector<LayerStep> without_code = printed_steps(slice.layer(code_z));
    const CustomGCode::LayerPosition place = place_before(without_code, without_code.size() / 2);
    slice.set_codes({ { code_z, CustomGCode::Custom, 1, "", parking_code, place } }, config);
    check_code_at(slice.layer(code_z), place, without_code);

    CHECK(count_of(slice.gcode, "\n" + start) == count_of(slice.gcode, "\n" + end));
    const std::string before = slice.gcode.substr(0, slice.gcode.find("\n" + mark));
    const std::string after  = slice.gcode.substr(before.size());
    CHECK(before.rfind("\n" + end) > before.rfind("\n" + start));
    CHECK(after.find("\n" + start) < after.find("\n" + end));
}

TEST_CASE("A spiral vase layer with a code inside it prints flat", "[InLayerCodes][SpiralVase]")
{
    const DynamicPrintConfig config = in_layer_config(1, {
        { "spiral_mode", true }, { "wall_loops", 1 }, { "sparse_infill_density", "0%" }, { "top_shell_layers", 0 },
    });
    Slice slice(config);
    const std::vector<LayerStep> spiral = printed_steps(slice.layer(code_z));
    REQUIRE(spiral.back().z > spiral.front().z);
    const double length = 0.5 * length_of(spiral, spiral.size());
    const auto   middle = std::find_if(spiral.begin(), spiral.end(), [&, sum = 0.](const LayerStep &step) mutable { return (sum += step.length) >= length; });
    const CustomGCode::LayerPosition place = place_before(spiral, middle - spiral.begin());
    slice.set_codes({ { code_z, CustomGCode::Custom, 1, "", parking_code, place } }, config);
    const std::vector<LayerStep> layer = slice.layer(code_z);
    CHECK(std::any_of(layer.begin(), layer.end(), [](const LayerStep &step) { return step.is_mark; }));
    for (const LayerStep &step : printed_steps(layer))
        if (std::abs(step.z - code_z) > 1e-3)
            FAIL_CHECK("printed at a height of " << step.z);
    const std::vector<LayerStep> above = printed_steps(slice.layer(code_z + 0.2));
    REQUIRE_FALSE(above.empty());
    CHECK(above.back().z > above.front().z);
}
