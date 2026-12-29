#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <catch2/catch_message.hpp>
#include <catch2/catch_tostring.hpp>
#include <boost/filesystem/operations.hpp>
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/calib.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/ModelArrange.hpp"
#include "libslic3r/Machine.hpp"
#include "libslic3r/MachineTopology.hpp"
#include "libslic3r/MultiNozzleUtils.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"

#include "test_helpers.hpp"
#include "test_utils.hpp"

#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <fstream>
#include <initializer_list>
#if defined(__GLIBC__)
#include <malloc.h>
#endif
#include <ios>
#include <regex>
#include <set>
#include <iterator>
#include <map>
#include <math.h>
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

using namespace Slic3r;

TEST_CASE("Kobra 2 layer-change templates do not emit numeric commands", "[GCode][Kobra2][Regression]")
{
    const char *template_key = GENERATE("before_layer_change_gcode", "layer_change_gcode");
    const std::string profile_path = std::string(PROFILES_DIR) + "/Anycubic/machine/Anycubic Kobra 2 0.4 nozzle.json";
    // CI test artifacts may omit the shipped profiles.
    if (!boost::filesystem::exists(profile_path))
        SKIP("shipped profile not present: " << profile_path);

    DynamicPrintConfig machine;
    ConfigSubstitutionContext substitutions{ForwardCompatibilitySubstitutionRule::Enable};
    std::map<std::string, std::string> metadata;
    std::string reason;
    machine.load_from_json(profile_path, substitutions, false, metadata, reason);
    INFO("profile: " << profile_path << "\nload reason: " << reason);
    REQUIRE(machine.has(template_key));
    REQUIRE_FALSE(machine.opt_string(template_key).empty());

    auto config = Test::multifilament_config(1, {
        {"gcode_flavor", "marlin"},
        {"layer_height", "0.2"},
        {"first_layer_height", "0.2"},
        {"use_relative_e_distances", "0"},
        {"machine_start_gcode", ""},
        {"machine_end_gcode", ""},
        {"before_layer_change_gcode", ""},
        {"layer_change_gcode", ""},
    });
    // Exercise each shipped template separately through a real G-code export.
    config.set_key_value(template_key, machine.option(template_key)->clone());
    const std::string gcode = Test::slice({Test::cube(1.)}, config);
    INFO("template: " << template_key);
    REQUIRE(gcode.find(";LAYER_CHANGE") != std::string::npos);

    GCodeReader reader;
    reader.parse_buffer(gcode, [](GCodeReader &, const GCodeReader::GCodeLine &line) {
        const auto command = line.cmd();
        if (!command.empty()) {
            INFO("executable line: " << line.raw());
            CHECK_FALSE(std::isdigit(static_cast<unsigned char>(command.front())));
        }
    });
}

TEST_CASE("ORCA_SOURCE_DATE_EPOCH makes custom G-code print the same time and random numbers on every export", "[GCode]")
{
    const ScopedEnvVar epoch("ORCA_SOURCE_DATE_EPOCH", "1000000000"); // 2001-09-09 01:46:40 UTC
    const auto config = Test::multifilament_config(1, {
        {"layer_height", "0.2"},
        {"first_layer_height", "0.2"},
        {"layer_change_gcode", "; clock [timestamp] roll {random(0, 1000000)}"},
    });
    const auto clock_lines = [&config]() {
        std::vector<std::string> lines;
        // A 2 mm cube at 0.2 mm layers changes layer several times, so random() is drawn several times.
        std::istringstream gcode(Test::slice({Test::cube(2.)}, config));
        for (std::string line; std::getline(gcode, line);)
            if (line.rfind("; clock ", 0) == 0)
                lines.push_back(line);
        return lines;
    };

    const std::vector<std::string> first = clock_lines();
    REQUIRE(first.size() > 1);
    for (const std::string &line : first)
        CHECK(line.rfind("; clock 20010909-014640 roll ", 0) == 0);
    // The sequence still advances from layer to layer. Only its starting point is fixed.
    CHECK(std::set<std::string>(first.begin(), first.end()).size() > 1);
    CHECK(clock_lines() == first);
}

TEST_CASE("Klipper object labels name each copy without the characters Klipper cannot parse", "[GCode]")
{
    const auto [name, label] = GENERATE(table<std::string, std::string>({
        {"my part (2)", "my_part_2"},
        {"(cube)", "cube"},
    }));
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", "klipper"}, {"exclude_object", "1"}});
    Print print;
    Model model;
    Test::init_print(std::vector<TriangleMesh>{Test::cube(20.)}, print, model, config, nullptr, false, 2);
    model.objects.front()->name = name;
    arrange_objects(model, BoundingBox{Point::new_scale(0., 0.), Point::new_scale(500., 500.)},
                    ArrangeParams{scaled(min_object_distance(config))});
    print.apply(model, config);

    const std::string gcode = Test::gcode(print);
    for (const char *copy : {"0", "1"}) {
        const std::string instance_label = label + "_id_0_copy_" + copy;
        INFO(instance_label);
        CHECK(gcode.find("EXCLUDE_OBJECT_DEFINE NAME=" + instance_label + " ") != std::string::npos);
        CHECK(gcode.find("EXCLUDE_OBJECT_START NAME=" + instance_label + "\n") != std::string::npos);
    }
}

TEST_CASE("The pressure advance pattern defines its objects with the flavor's own command", "[GCode]")
{
    const std::string flavor  = GENERATE(as<std::string>{}, "klipper", "marlin", "marlin2", "reprapfirmware");
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", flavor}, {"exclude_object", "1"},
                                   {"machine_start_gcode", ";PRINT_AREA {first_layer_print_min[0]},{first_layer_print_min[1]} "
                                                           "{first_layer_print_max[0]},{first_layer_print_max[1]}"}});
    Print print;
    Model model;
    const BoundingBoxf bed{config.option<ConfigOptionPoints>("printable_area")->values};
    Test::init_print(std::vector<TriangleMesh>{Test::cube(20.)}, print, model, config, nullptr, false, 2);
    arrange_objects(model, BoundingBox{Point::new_scale(bed.min.x(), bed.min.y()), Point::new_scale(bed.max.x(), bed.max.y())},
                    ArrangeParams{scaled(min_object_distance(config))});
    print.apply(model, config);
    Calib_Params params;
    params.mode = CalibMode::Calib_PA_Pattern;
    print.set_calib_params(params);

    const std::string gcode = Test::gcode(print);
    const size_t      end   = gcode.find("; EXECUTABLE_BLOCK_END");
    REQUIRE(end != std::string::npos);
    const std::string executable_block = gcode.substr(0, end);

    size_t                             klipper_defines = 0, named_objects = 0;
    std::string                        longest_m486;
    std::map<std::string, std::string> define_lines_by_name;
    std::set<std::string>              started_names, ended_names;
    std::istringstream                 lines(executable_block);
    for (std::string line; std::getline(lines, line);) {
        // The start and stop markers write nothing after the name.
        const auto rest_after = [&line](std::string_view prefix) -> std::optional<std::string> {
            if (line.compare(0, prefix.size(), prefix) != 0)
                return std::nullopt;
            return line.substr(prefix.size());
        };
        if (const auto defined = rest_after("EXCLUDE_OBJECT_DEFINE NAME=")) {
            define_lines_by_name.emplace(defined->substr(0, defined->find(' ')), line);
            ++klipper_defines;
        } else if (const auto started = rest_after("EXCLUDE_OBJECT_START NAME=")) {
            started_names.insert(*started);
        } else if (const auto ended = rest_after("EXCLUDE_OBJECT_END NAME=")) {
            ended_names.insert(*ended);
        } else if (line.rfind("M486", 0) == 0) {
            // The start and stop markers write only M486 S.
            if (line.find(" A") != std::string::npos)
                ++named_objects;
            if (line.size() > longest_m486.size())
                longest_m486 = line;
        }
    }

    struct Label
    {
        std::string name, id;
    };
    std::vector<Label> labels;
    for (const PrintObject *object : print.objects())
        for (const PrintInstance &inst : object->instances())
            labels.push_back({get_instance_name(object, inst.id), std::to_string(inst.unique_id)});
    REQUIRE(labels.size() == 2);

    CAPTURE(flavor);
    if (flavor == "klipper") {
        const auto join = [](const std::set<std::string> &names) {
            std::string joined;
            for (const std::string &name : names)
                joined += (joined.empty() ? "" : ", ") + name;
            return joined;
        };
        std::set<std::string> expected, defined_names;
        for (const Label &label : labels)
            expected.insert(label.name);
        for (const auto &define : define_lines_by_name)
            defined_names.insert(define.first);
        // Klipper keys the definition, the start and the stop on one name, so a definition no marker
        // uses cancels nothing.
        CAPTURE(join(expected), join(defined_names), join(started_names), join(ended_names));
        CHECK(defined_names == expected);
        CHECK(started_names == expected);
        CHECK(ended_names == expected);
        // Catches a name defined twice, which Klipper lists twice and the set above collapses.
        CHECK(klipper_defines == labels.size());
        CHECK(executable_block.find("Orca-PA-Calibration-Test") == std::string::npos);
        // Klipper registers an object from its start marker on its own, so a definition adds
        // something only when it comes first and has an outline.
        CHECK(executable_block.find("EXCLUDE_OBJECT_DEFINE") < executable_block.find("EXCLUDE_OBJECT_START"));
        const auto bounds_after = [](const std::string &text, const std::string &key) {
            BoundingBoxf bounds;
            const size_t at = text.find(key);
            if (at == std::string::npos)
                return bounds;
            const std::string points = text.substr(at, text.find('\n', at) - at);
            const std::regex  point(R"((-?[\d.]+),(-?[\d.]+))");
            for (std::sregex_iterator it(points.begin(), points.end(), point), last; it != last; ++it)
                bounds.merge(Vec2d(std::stod((*it)[1]), std::stod((*it)[2])));
            return bounds;
        };
        const BoundingBoxf print_area = bounds_after(executable_block, ";PRINT_AREA ");
        REQUIRE(print_area.defined);
        for (const auto &define : define_lines_by_name) {
            const std::string &definition = define.second;
            CAPTURE(definition);
            CHECK(definition.find(" CENTER=") != std::string::npos);
            // Adaptive bed mesh and purge macros read the outlines to find where the print is.
            const BoundingBoxf outline = bounds_after(definition, " POLYGON=");
            CHECK(outline.defined);
            CHECK(outline.contains(print_area.min));
            CHECK(outline.contains(print_area.max));
        }
        CHECK(executable_block.find("M486") == std::string::npos);
    } else {
        CHECK(executable_block.find("EXCLUDE_OBJECT") == std::string::npos);
        for (const Label &label : labels) {
            const std::string define = flavor == "reprapfirmware" ? "M486 S" + label.id + " A\"" + label.name + "\""
                                                                  : "M486 S" + label.id + "\nM486 A" + label.name;
            CAPTURE(define);
            CHECK(executable_block.find(define) != std::string::npos);
            CHECK(executable_block.find(define + "\nM486 S-1") != std::string::npos);
        }
        CHECK(named_objects == labels.size());
        constexpr size_t buddy_max_cmd_size = 96;
        CAPTURE(longest_m486);
        CHECK_FALSE(longest_m486.empty());
        // The buffer holds the command and its terminator.
        CHECK(longest_m486.size() < buddy_max_cmd_size);
    }
}

TEST_CASE("The pressure advance line test labels no objects on any flavor", "[GCode]")
{
    const std::string  flavor = GENERATE(as<std::string>{}, "klipper", "marlin", "marlin2", "reprapfirmware");
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", flavor}, {"exclude_object", "1"}});
    Print print;
    Model model;
    Test::init_print(std::vector<TriangleMesh>{Test::cube(20.)}, print, model, config);
    Calib_Params params;
    params.mode = CalibMode::Calib_PA_Line;
    print.set_calib_params(params);

    GCodeProcessorResult result;
    const std::string    gcode = Test::gcode(print, &result);
    const size_t         end   = gcode.find("; EXECUTABLE_BLOCK_END");
    REQUIRE(end != std::string::npos);
    const std::string executable_block = gcode.substr(0, end);

    // Both absences below would also hold with labeling switched off, or with nothing on the plate.
    REQUIRE(result.label_object_enabled);
    REQUIRE_FALSE(print.objects().empty());

    CAPTURE(flavor);
    // The line test prints its own pattern instead of the objects, so none of them start or stop.
    CHECK(executable_block.find("EXCLUDE_OBJECT") == std::string::npos);
    CHECK(executable_block.find("M486") == std::string::npos);
}

namespace {

// Z of the nozzle at each layer change when the firmware skips every move inside a label block, keyed by the Z
// that layer prints at. With every object excluded, only the moves between the blocks are left.
std::map<double, double> nozzle_z_outside_labels(const std::string &gcode)
{
    std::map<double, double> z_by_layer;
    std::optional<double>    layer_z;
    double                   nozzle_z  = 0.;
    bool                     in_object = false;
    std::istringstream       lines(gcode);
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind(";Z:", 0) == 0) {
            layer_z = std::stod(line.substr(3));
        } else if (line.rfind("EXCLUDE_OBJECT_START", 0) == 0 || (line.rfind("M486 S", 0) == 0 && line.rfind("M486 S-1", 0) != 0)) {
            in_object = true;
            // The nozzle stays here until this block ends. Objects are defined before the first layer.
            if (layer_z)
                z_by_layer.emplace(*layer_z, nozzle_z);
        } else if (line.rfind("EXCLUDE_OBJECT_END", 0) == 0 || line.rfind("M486 S-1", 0) == 0) {
            in_object = false;
        } else if (!in_object && line.rfind("G1 ", 0) == 0) {
            const size_t z = line.find(" Z");
            if (z != std::string::npos && z < line.find(';'))
                nozzle_z = std::stod(line.substr(z + 2));
        }
    }
    return z_by_layer;
}

} // namespace

TEST_CASE("The nozzle leaves a finished object when the objects still printing are excluded", "[GCode]")
{
    const std::string  flavor   = GENERATE(as<std::string>{}, "klipper", "marlin2", "reprapfirmware");
    const std::string  hop_type = GENERATE(as<std::string>{}, "Normal Lift", "Slope Lift", "Spiral Lift");
    const std::string  z_hop    = GENERATE(as<std::string>{}, "0", "0.4");
    DynamicPrintConfig config   = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"gcode_flavor", flavor},
        {"exclude_object", "1"},
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"z_hop", z_hop},
        {"z_hop_types", hop_type},
    });
    CAPTURE(flavor, hop_type, z_hop);

    // A 2 mm part is finished after 10 layers, beside a part that is 4 mm tall.
    const double                   short_top = 2., tall_top = 4.;
    const std::map<double, double> z_by_layer = nozzle_z_outside_labels(
        Test::slice({make_cube(20., 20., short_top), make_cube(20., 20., tall_top)}, config));

    size_t layers_above_short = 0;
    for (const auto &[layer_z, nozzle_z] : z_by_layer) {
        if (layer_z < short_top + EPSILON)
            continue;
        ++layers_above_short;
        CAPTURE(layer_z);
        CHECK(nozzle_z > layer_z - EPSILON);
    }
    CHECK(layers_above_short == 10);
}

TEST_CASE("The layer change moves Z with the first travel while no object is finished", "[GCode]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"gcode_flavor", "klipper"},
        {"exclude_object", "1"},
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"z_hop", "0.4"},
        {"z_hop_types", "Spiral Lift"},
    });

    // Two 2 mm parts are finished on the same layer, so every layer prints both.
    const std::map<double, double> z_by_layer = nozzle_z_outside_labels(
        Test::slice({make_cube(20., 20., 2.), make_cube(20., 20., 2.)}, config));

    REQUIRE(z_by_layer.size() == 10);
    for (auto it = std::next(z_by_layer.begin()); it != z_by_layer.end(); ++it) {
        CAPTURE(it->first);
        CHECK(it->second < it->first - EPSILON);
    }
}

// The outline written to EXCLUDE_OBJECT_DEFINE is simplified with exclude_object_tolerance. A larger value must
// leave fewer points, which keeps the exclude-object array small on printers that stall while parsing it.
TEST_CASE("A larger exclude object tolerance writes fewer outline points", "[GCode]")
{
    const auto slice_with_tolerance = [](const std::string &tolerance) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict({{"gcode_flavor", "klipper"}, {"exclude_object", "1"},
                                       {"exclude_object_tolerance", tolerance}});
        // Default facet angle (2 degrees): 180 hull points, well inside either tolerance.
        return Test::slice({make_cylinder(20., 5.)}, config);
    };
    // Points of the POLYGON=[[x,y],...] on the first EXCLUDE_OBJECT_DEFINE line.
    const auto polygon_points = [](const std::string &gcode) {
        const size_t define = gcode.find("EXCLUDE_OBJECT_DEFINE");
        REQUIRE(define != std::string::npos);
        const size_t begin = gcode.find("POLYGON=", define);
        REQUIRE(begin != std::string::npos);
        const std::string polygon = gcode.substr(begin, gcode.find('\n', begin) - begin);
        size_t points = 1;
        for (size_t pos = polygon.find("],["); pos != std::string::npos; pos = polygon.find("],[", pos + 1))
            ++points;
        return points;
    };

    const size_t fine   = polygon_points(slice_with_tolerance("0.1"));
    const size_t coarse = polygon_points(slice_with_tolerance("0.4"));
    INFO("points at 0.1 mm: " << fine << ", at 0.4 mm: " << coarse);
    CHECK(coarse >= 4);
    CHECK(coarse < fine);
}

// Existing profiles must keep writing the outlines they wrote when the tolerance was a constant 0.1 mm.
TEST_CASE("The exclude object tolerance defaults to the former fixed 0.1 mm", "[GCode]")
{
    CHECK_THAT(DynamicPrintConfig::full_print_config().opt_float("exclude_object_tolerance"),
               Catch::Matchers::WithinAbs(0.1, 1e-9));
}

TEST_CASE("The filament flow ratio scales the extruded length once", "[GCode]")
{
    // Retraction off, so every positive relative E move is extrusion and scales with the ratio.
    auto extruded_length = [](double flow_ratio) {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict({ { "use_relative_e_distances", "1" }, { "retraction_length", "0" }, { "wipe", "0" } });
        config.set_key_value("filament_flow_ratio", new ConfigOptionFloatsNullable{ flow_ratio });
        double total = 0.;
        GCodeReader reader;
        reader.parse_buffer(Test::slice({ Test::cube(20) }, config),
                            [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
                                if ((line.cmd_is("G1") || line.cmd_is("G2") || line.cmd_is("G3")) && line.has_e() && line.e() > 0.f)
                                    total += line.e();
                            });
        return total;
    };

    const double full = extruded_length(1.);
    REQUIRE(full > 0.);
    CHECK_THAT(extruded_length(0.9) / full, Catch::Matchers::WithinRel(0.9, 1e-3));
}

// The filament option is hidden when the printer lacks chamber control, but it keeps its stored value,
// so the printer option has to gate the chamber commands on its own.
TEST_CASE("Chamber temperature commands are written only when the printer supports chamber control", "[GCode]")
{
    const bool printer_supports = GENERATE(false, true);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "support_chamber_temp_control", printer_supports ? "1" : "0" },
                                    { "activate_chamber_temp_control", "1" },
                                    { "chamber_temperature", "50" },
                                    { "machine_start_gcode", "" },
                                    { "machine_end_gcode", "" } });
    const std::string gcode = Test::slice({ Test::cube(20) }, config);

    DYNAMIC_SECTION("printer supports chamber control: " << printer_supports) {
        CHECK((gcode.find("M191 S50") != std::string::npos) == printer_supports);
        CHECK((gcode.find("M141 S0") != std::string::npos) == printer_supports);
    }
}

TEST_CASE("Retract after outer wall retracts on a travel shorter than the threshold", "[GCode]")
{
    const bool enabled = GENERATE(false, true);
    CAPTURE(enabled);
    // Inner-outer-inner order puts a short travel between the outer wall and the next inner wall;
    // the 5 mm threshold alone would skip its retraction.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "gcode_flavor", "marlin2" },
        { "layer_height", "0.2" },
        { "initial_layer_print_height", "0.2" },
        { "wall_loops", "3" },
        { "wall_sequence", "inner-outer-inner wall" },
        { "top_shell_layers", "0" },
        { "bottom_shell_layers", "0" },
        { "sparse_infill_density", "0%" },
        { "retraction_length", "0.8" },
        { "retraction_minimum_travel", "5" },
        { "retract_when_changing_layer", "0" },
        { "wipe", "0" },
        { "z_hop", "0" },
        { "gcode_comments", "1" },
        { "machine_start_gcode", "" },
        { "machine_end_gcode", "" },
        { "retract_after_outer_wall", enabled ? "1" : "0" },
    });
    const std::string output = Test::slice({ make_cube(10., 10., 1.) }, config);

    const std::string &role_tag = GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, false);
    ExtrusionRole role = erNone;
    ExtrusionRole last_extruded = erNone;
    double retraction = 0.;
    size_t exits = 0;
    size_t entries = 0;
    GCodeReader parser;
    parser.apply_config(config);
    parser.parse_buffer(output, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.comment().find(role_tag) == 0)
            role = ExtrusionEntity::string_to_role(line.comment().substr(role_tag.size()));
        if (line.extruding(self) && line.dist_XY(self) > EPSILON) {
            if (last_extruded == erExternalPerimeter && role != erExternalPerimeter) {
                REQUIRE(role == erPerimeter);
                ++exits;
                CHECK_THAT(retraction, Catch::Matchers::WithinAbs(enabled ? 0.8 : 0., 0.00005));
            } else if (last_extruded == erPerimeter && role == erExternalPerimeter) {
                // The short travel from an inner wall to the outer wall keeps the threshold.
                ++entries;
                CHECK_THAT(retraction, Catch::Matchers::WithinAbs(0., 0.00005));
            }
            last_extruded = role;
            retraction = 0.;
        } else if (line.retracting(self)) {
            retraction -= line.dist_E(self);
        }
    });
    // The 1 mm cube has five 0.2 mm layers, each printing an inner wall, the outer wall and another inner wall.
    REQUIRE(exits == 5);
    REQUIRE(entries == 5);
}

TEST_CASE("Retract after outer wall retracts on a layer change that follows the outer wall", "[GCode]")
{
    const bool enabled = GENERATE(false, true);
    CAPTURE(enabled);
    // Inner/outer order ends every layer with the outer wall. Without a retraction on layer change, only
    // this option retracts on the short travel to the next layer; the 5 mm threshold alone would skip it.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "gcode_flavor", "marlin2" },
        { "layer_height", "0.2" },
        { "initial_layer_print_height", "0.2" },
        { "wall_loops", "2" },
        { "wall_sequence", "inner wall/outer wall" },
        { "top_shell_layers", "0" },
        { "bottom_shell_layers", "0" },
        { "sparse_infill_density", "0%" },
        { "skirt_loops", "0" },
        { "brim_type", "no_brim" },
        { "retraction_length", "0.8" },
        { "retraction_minimum_travel", "5" },
        { "retract_when_changing_layer", "0" },
        { "wipe", "0" },
        { "z_hop", "0" },
        { "gcode_comments", "1" },
        { "machine_start_gcode", "" },
        { "machine_end_gcode", "" },
        { "retract_after_outer_wall", enabled ? "1" : "0" },
    });
    const std::string output = Test::slice({ make_cube(10., 10., 1.) }, config);

    const std::string &role_tag = GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, false);
    ExtrusionRole role = erNone;
    ExtrusionRole last_extruded = erNone;
    double last_z = 0.;
    double retraction = 0.;
    double travel = 0.;
    size_t layer_changes = 0;
    GCodeReader parser;
    parser.apply_config(config);
    parser.parse_buffer(output, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.comment().find(role_tag) == 0)
            role = ExtrusionEntity::string_to_role(line.comment().substr(role_tag.size()));
        if (line.extruding(self) && line.dist_XY(self) > EPSILON) {
            // The first extrusion on a new layer closes the travel that left the layer below.
            if (last_extruded != erNone && self.z() - last_z > EPSILON) {
                ++layer_changes;
                REQUIRE(last_extruded == erExternalPerimeter);
                REQUIRE(role == erPerimeter);
                REQUIRE(travel < 5.);
                CHECK_THAT(retraction, Catch::Matchers::WithinAbs(enabled ? 0.8 : 0., 0.00005));
            }
            last_extruded = role;
            last_z = self.z();
            retraction = 0.;
            travel = 0.;
        } else {
            if (line.retracting(self))
                retraction -= line.dist_E(self);
            travel += line.dist_XY(self);
        }
    });
    // The 1 mm cube has five 0.2 mm layers, so four layer changes.
    REQUIRE(layer_changes == 4);
}

TEST_CASE("Retract after outer wall tells walls apart by wall index on a full overhang", "[GCode]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);
    // A 10 mm plate on a 2 mm pillar: the plate's first layer prints all three walls in mid air, so every
    // path there has the overhang role. Only the outer wall may skip the 5 mm threshold.
    TriangleMesh mesh = make_cube(2., 2., 1.);
    TriangleMesh plate = make_cube(10., 10., 0.4);
    plate.translate(-4.f, -4.f, 1.f);
    mesh.merge(plate);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "gcode_flavor", "marlin2" },
        { "wall_generator", wall_generator },
        { "layer_height", "0.2" },
        { "initial_layer_print_height", "0.2" },
        { "wall_loops", "3" },
        { "wall_sequence", "inner-outer-inner wall" },
        { "detect_overhang_wall", "1" },
        { "extra_perimeters_on_overhangs", "0" },
        { "top_shell_layers", "0" },
        { "bottom_shell_layers", "0" },
        { "sparse_infill_density", "0%" },
        { "retraction_length", "0.8" },
        { "retraction_minimum_travel", "5" },
        { "retract_when_changing_layer", "0" },
        { "wipe", "0" },
        { "z_hop", "0" },
        { "gcode_comments", "1" },
        { "machine_start_gcode", "" },
        { "machine_end_gcode", "" },
        { "retract_after_outer_wall", "1" },
    });
    const std::string output = Test::slice({ mesh }, config);

    // Walls on the plate's first layer (1.0 to 1.2 mm) in print order, with what follows each of them.
    struct Wall { double length = 0.; ExtrusionRole role = erNone; double retraction = 0.; double travel = 0.; };
    std::vector<Wall> walls;
    const std::string &role_tag = GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, false);
    ExtrusionRole role = erNone;
    GCodeReader parser;
    parser.apply_config(config);
    parser.parse_buffer(output, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.comment().find(role_tag) == 0)
            role = ExtrusionEntity::string_to_role(line.comment().substr(role_tag.size()));
        if (std::abs(self.z() - 1.2) > 0.001)
            return;
        if (line.extruding(self) && line.dist_XY(self) > EPSILON) {
            // Other extrusions on the layer, if any appear, are not walls.
            if (!is_perimeter(role))
                return;
            // A travel separates one wall from the next.
            if (walls.empty() || walls.back().travel > EPSILON)
                walls.emplace_back();
            walls.back().length += line.dist_XY(self);
            walls.back().role = role;
        } else if (!walls.empty()) {
            if (line.retracting(self))
                walls.back().retraction -= line.dist_E(self);
            walls.back().travel += line.dist_XY(self);
        }
    });

    REQUIRE(walls.size() == 3);
    // The outer wall is the longest loop, printed between the two inner walls.
    const auto outer = std::max_element(walls.begin(), walls.end(),
                                        [](const Wall &a, const Wall &b) { return a.length < b.length; });
    REQUIRE(outer == walls.begin() + 1);
    for (const Wall &wall : walls)
        REQUIRE(wall.role == erOverhangPerimeter);
    for (size_t i = 0; i + 1 < walls.size(); ++i) {
        CAPTURE(i);
        REQUIRE(walls[i].travel < 5.);
        CHECK_THAT(walls[i].retraction, Catch::Matchers::WithinAbs(i == 1 ? 0.8 : 0., 0.00005));
    }
}

TEST_CASE("Retract after outer wall is on by default", "[GCode]")
{
    const DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    CHECK(config.opt_bool("retract_after_outer_wall"));
}

// Firmwares read the compatibility header lines (Anycubic's GoKlipper heats the bed with
// first_layer_bed_temperature), so they must describe the filament the plate prints, not filament 1.
TEST_CASE("The G-code header names the first layer temperatures of the filament the plate prints", "[GCode]")
{
    const std::string formula = GENERATE("by_first_filament", "by_highest_temp");
    DYNAMIC_SECTION("bed_temperature_formula " << formula) {
        // Filament 1: bed 60, nozzle 200. Filament 2: bed 100, nozzle 250. Everything prints with filament 2.
        DynamicPrintConfig config = Test::multifilament_config(2, {
            {"bed_temperature_formula", formula},
            // Authored 1..n as PresetBundle writes it; the all-1s default collapses every per-filament value
            // to filament 1.
            {"filament_self_index", "1,2"},
            {"filament_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
            {"enable_prime_tower", 0},
            {"nozzle_temperature_initial_layer", "200,250"},
            {"nozzle_temperature", "200,250"},
            {"supertack_plate_temp_initial_layer", "60,100"},
            {"cool_plate_temp_initial_layer", "60,100"},
            {"textured_cool_plate_temp_initial_layer", "60,100"},
            {"eng_plate_temp_initial_layer", "60,100"},
            {"hot_plate_temp_initial_layer", "60,100"},
            {"textured_plate_temp_initial_layer", "60,100"},
            {"sparse_infill_filament_id", 2},
            {"internal_solid_filament_id", 2},
            {"top_surface_filament_id", 2},
            {"bottom_surface_filament_id", 2},
            {"outer_wall_filament_id", 2},
            {"inner_wall_filament_id", 2},
            {"skirt_loops", 0},
            {"brim_type", "no_brim"},
        });
        const std::string gcode = Test::slice({Test::cube(20)}, config);

        const auto header_value = [&gcode](const std::string& key) {
            const std::string token = "; " + key + " = ";
            const size_t pos = gcode.find(token);
            REQUIRE(pos != std::string::npos);
            return std::stoi(gcode.substr(pos + token.size()));
        };
        CHECK(header_value("first_layer_bed_temperature") == 100);
        CHECK(header_value("first_layer_temperature") == 250);
    }
}

// Printing by object reassigns the initial filament to each object's first filament while it emits the objects, so
// the header must still name the filament the print starts with: the firmware heats the bed for the first object.
TEST_CASE("The G-code header names the first object's filament when printing by object", "[GCode]")
{
    // Filament 1: bed 60, nozzle 200. Filament 2: bed 100, nozzle 250. Object 1 prints with filament 2, object 2
    // with filament 1.
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"print_sequence", "by object"},
        {"bed_temperature_formula", "by_first_filament"},
        {"filament_self_index", "1,2"},
        {"filament_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"enable_prime_tower", 0},
        {"nozzle_temperature_initial_layer", "200,250"},
        {"nozzle_temperature", "200,250"},
        {"supertack_plate_temp_initial_layer", "60,100"},
        {"cool_plate_temp_initial_layer", "60,100"},
        {"textured_cool_plate_temp_initial_layer", "60,100"},
        {"eng_plate_temp_initial_layer", "60,100"},
        {"hot_plate_temp_initial_layer", "60,100"},
        {"textured_plate_temp_initial_layer", "60,100"},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
    });
    const std::string gcode = Test::slice_with_object_overrides({Test::cube(20), Test::cube(20)}, config,
                                                                {{{"extruder", "2"}}, {{"extruder", "1"}}});

    // Filament 2 starts and filament 1 follows, so the last object's filament differs from the first one's.
    const size_t first_t1 = gcode.find("\nT1");
    const size_t first_t0 = gcode.find("\nT0");
    REQUIRE(first_t1 != std::string::npos);
    REQUIRE(first_t0 != std::string::npos);
    REQUIRE(first_t1 < first_t0);

    const auto header_value = [&gcode](const std::string& key) {
        const std::string token = "; " + key + " = ";
        const size_t pos = gcode.find(token);
        REQUIRE(pos != std::string::npos);
        return std::stoi(gcode.substr(pos + token.size()));
    };
    CHECK(header_value("first_layer_bed_temperature") == 100);
    CHECK(header_value("first_layer_temperature") == 250);
}

// A filament that starts above the first layer, such as a support interface, never touches the bed. Heating the
// bed to its temperature would soften the filament the part stands on, so only first layer filaments count.
TEST_CASE("The highest temperature bed formula ignores filaments that start above the first layer", "[GCode]")
{
    // Filament 1: bed 65 on the first layer, 60 after it. Filament 2: bed 100. A 30 mm cap on a 10 mm tall stem prints
    // with filament 1 and is supported from the bed, the support with filament 1 and its interface under the cap
    // with filament 2.
    TriangleMesh mesh = make_cube(10, 10, 10);
    mesh.translate(10, 10, 0);
    TriangleMesh cap = make_cube(30, 30, 2);
    cap.translate(0, 0, 10);
    mesh.merge(cap);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"bed_temperature_formula", "by_highest_temp"},
        {"enable_prime_tower", 0},
        {"enable_support", 1},
        {"support_filament", 1},
        {"support_interface_filament", 2},
        {"supertack_plate_temp_initial_layer", "65,100"},
        {"cool_plate_temp_initial_layer", "65,100"},
        {"textured_cool_plate_temp_initial_layer", "65,100"},
        {"eng_plate_temp_initial_layer", "65,100"},
        {"hot_plate_temp_initial_layer", "65,100"},
        {"textured_plate_temp_initial_layer", "65,100"},
        {"supertack_plate_temp", "60,100"},
        {"cool_plate_temp", "60,100"},
        {"textured_cool_plate_temp", "60,100"},
        {"eng_plate_temp", "60,100"},
        {"hot_plate_temp", "60,100"},
        {"textured_plate_temp", "60,100"},
        {"skirt_loops", 0},
        {"brim_type", "no_brim"},
    });
    const std::string gcode = Test::slice({mesh}, config);
    REQUIRE(gcode.find("\nT1") != std::string::npos);

    std::vector<int> bed_temps;
    std::istringstream lines(gcode);
    for (std::string line; std::getline(lines, line);)
        if (line.rfind("M140 S", 0) == 0 || line.rfind("M190 S", 0) == 0)
            bed_temps.push_back(std::stoi(line.substr(6)));
    INFO("bed temperatures: " << Catch::Detail::stringify(bed_temps));
    REQUIRE_FALSE(bed_temps.empty());
    CHECK(bed_temps.front() == 65);
    CHECK(std::find(bed_temps.begin(), bed_temps.end(), 60) != bed_temps.end());
    CHECK(std::find(bed_temps.begin(), bed_temps.end(), 100) == bed_temps.end());
}

TEST_CASE("Object label comments number each object and copy with or without exclude object", "[GCode]")
{
    // repetier has no exclude-object commands, so set_object_info() writes nothing for it.
    // BBL printers write M624/M625 skip blocks whatever exclude_object is set to.
    const auto [flavor, exclude_object, bbl] = GENERATE(table<std::string, std::string, bool>({
        {"marlin2", "0", false},
        {"klipper", "0", false},
        {"klipper", "1", false},
        {"repetier", "1", false},
        {"marlin2", "0", true},
    }));
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"gcode_flavor", flavor}, {"exclude_object", exclude_object}, {"gcode_label_objects", "1"}});
    Print print;
    print.set_machine(Machine::from_bambu_flag(bbl));
    Model model;
    Test::init_print(std::vector<TriangleMesh>{Test::cube(20.), Test::cube(20.)}, print, model, config, nullptr, false, 2);
    arrange_objects(model, BoundingBox{Point::new_scale(0., 0.), Point::new_scale(500., 500.)},
                    ArrangeParams{scaled(min_object_distance(config))});
    print.apply(model, config);

    const std::string gcode = Test::gcode(print);
    INFO(flavor << ", exclude_object " << exclude_object << ", BBL " << bbl);
    for (const char *label : {"id:0 copy 0", "id:0 copy 1", "id:1 copy 0", "id:1 copy 1"}) {
        INFO(label);
        CHECK(gcode.find("; printing object object.stl " + std::string(label) + "\n") != std::string::npos);
    }
    if (bbl)
        for (const PrintObject *object : print.objects())
            for (const PrintInstance &instance : object->instances()) {
                const std::string label_id = std::to_string(instance.model_instance->get_labeled_id());
                INFO("label id " << label_id);
                CHECK(gcode.find("; start printing object, unique label id: " + label_id + "\nM624 ") != std::string::npos);
                CHECK(gcode.find("; stop printing object, unique label id: " + label_id + "\nM625\n") != std::string::npos);
            }
}

TEST_CASE("Sparse infill only arc fitting emits arcs in the sparse infill alone", "[GCode]")
{
    const auto arcs_per_type = [](const char *arc_fitting) {
        // 360 facets keep the walls and the concentric infill within the resolution of a circle, so both fit arcs.
        const std::string gcode = Test::slice({ make_cylinder(25.0, 10.0, 2.0 * PI / 360.0) }, {
            { "enable_arc_fitting",    arc_fitting },
            { "sparse_infill_pattern", "concentric" },
            { "sparse_infill_density", "20%" },
            { "z_hop",                 "0" },
        });
        std::map<std::string, size_t> arcs;
        std::istringstream input(gcode);
        std::string line, type;
        while (std::getline(input, line)) {
            if (line.rfind(";TYPE:", 0) == 0)
                type = line.substr(6);
            else if (line.rfind("G2 ", 0) == 0 || line.rfind("G3 ", 0) == 0)
                ++arcs[type];
        }
        return arcs;
    };

    CHECK(arcs_per_type("enabled").count("Outer wall") == 1);

    const std::map<std::string, size_t> sparse_only = arcs_per_type("sparse_infill");
    CHECK(sparse_only.count("Sparse infill") == 1);
    for (const auto &[type, count] : sparse_only) {
        INFO(type << ": " << count << " arcs");
        CHECK(type == "Sparse infill");
    }

    CHECK(arcs_per_type("disabled").empty());
}

TEST_CASE("Exported moves use the decimal places selected by the G-code precision option, and supports use the standard ones", "[GCode]")
{
    const bool high_precision = GENERATE(false, true);
    CAPTURE(high_precision);
    // The pressure equalizer rewrites moves after the writer has formatted them.
    const std::string gcode = Test::slice({ Test::TestMesh::overhang }, {
        { "high_precision_gcode",                high_precision },
        { "max_volumetric_extrusion_rate_slope", 10 },
        { "enable_support",                      1 },
        { "use_relative_e_distances",            1 },
    });

    // Trailing zeros are not written, so the longest fraction per axis shows the precision in use.
    // Only the extrusions of a support are counted apart: its travels that change Z, and the travel to the object
    // path after it, keep the precision of the option.
    std::map<char, size_t> max_decimals;
    std::map<char, size_t> max_support_decimals;
    size_t support_extrusions = 0;
    bool in_support = false;
    std::istringstream input(gcode);
    std::string line;
    while (std::getline(input, line)) {
        if (line.rfind(";TYPE:", 0) == 0)
            in_support = line.rfind(";TYPE:Support", 0) == 0;
        if (line.rfind("G1 ", 0) != 0 && line.rfind("G2 ", 0) != 0 && line.rfind("G3 ", 0) != 0)
            continue;
        std::istringstream words(line.substr(0, line.find(';')));
        std::string word;
        words >> word;
        std::map<char, std::string> values;
        while (words >> word)
            values[word.front()] = word.substr(1);
        // With relative E distances, a positive E on an XY move is an extrusion.
        const bool extrusion = (values.count('X') || values.count('Y')) && values.count('E') && values['E'].front() != '-';
        const bool support_extrusion = in_support && extrusion;
        support_extrusions += support_extrusion;
        for (const auto &[axis, value] : values) {
            const size_t point = value.find('.');
            size_t &decimals = (support_extrusion ? max_support_decimals : max_decimals)[axis];
            decimals = std::max(decimals, point == std::string::npos ? size_t(0) : value.size() - point - 1);
        }
    }

    const size_t xyz_decimals = high_precision ? 4 : 3;
    const size_t e_decimals   = high_precision ? 6 : 5;
    CHECK(max_decimals['X'] == xyz_decimals);
    CHECK(max_decimals['Y'] == xyz_decimals);
    CHECK(max_decimals['Z'] <= xyz_decimals);
    CHECK(max_decimals['E'] == e_decimals);
    CHECK(max_decimals['F'] <= 3);
    // Supports are removed after printing, so they keep the standard precision.
    REQUIRE(support_extrusions > 0);
    CHECK(max_support_decimals['X'] == 3);
    CHECK(max_support_decimals['Y'] == 3);
    CHECK(max_support_decimals['E'] == 5);
}

TEST_CASE("An exported G-code's settings load back as the settings it was sliced with", "[GCode]")
{
    // Two filaments, so the config block carries the flush matrix already multiplied by flush_multiplier.
    const double file_multiplier = GENERATE(0.5, 0.);
    // The config block leaves prime_volume_mode out, so the receiver's choice has to survive the load.
    const PrimeVolumeMode mode = GENERATE(PrimeVolumeMode::pvmDefault, PrimeVolumeMode::pvmFast);
    CAPTURE(file_multiplier, int(mode));
    const DynamicPrintConfig config = Test::multifilament_config(2, {
        { "flush_multiplier", std::to_string(file_multiplier) },
        { "printable_area", "0x0,250x0,250x210,0x210" },
        { "printable_height", "180" },
    });
    Print print;
    Model model;
    Test::init_print(std::vector<TriangleMesh>{ Test::cube(20.) }, print, model, config, nullptr, false);
    ScopedTemporaryFile file(".gcode");
    {
        std::ofstream os(file.string(), std::ios::binary);
        os << Test::gcode(print);
        REQUIRE(os.good());
    }

    PresetBundle bundle;
    bundle.project_config.option<ConfigOptionEnum<PrimeVolumeMode>>("prime_volume_mode")->value = mode;
    const std::vector<double> fast_multiplier = bundle.project_config.option<ConfigOptionFloats>("flush_multiplier_fast")->values;
    ConfigSubstitutions substitutions;
    bundle.load_config_model(file.string(), bundle.config_from_gcode(file.string(), ForwardCompatibilitySubstitutionRule::Enable, substitutions));

    const DynamicPrintConfig &printer = bundle.printers.get_edited_preset().config;
    CHECK(printer.opt_serialize("printable_area") == config.opt_serialize("printable_area"));
    CHECK_THAT(printer.opt_float("printable_height"), Catch::Matchers::WithinAbs(180., 1e-6));
    // The multipliers stay with the project after the file is closed and scale every table the app recalculates,
    // so they are the file's own and, for Fast mode, which the block leaves out, the receiver's.
    const std::vector<double> &multiplier = bundle.project_config.option<ConfigOptionFloats>("flush_multiplier")->values;
    const std::vector<double> &fast_after = bundle.project_config.option<ConfigOptionFloats>("flush_multiplier_fast")->values;
    REQUIRE(multiplier.size() == 1);
    REQUIRE(fast_multiplier.size() == 1);
    REQUIRE(fast_after.size() == 1);
    CHECK_THAT(multiplier[0], Catch::Matchers::WithinAbs(file_multiplier, 1e-9));
    CHECK_THAT(fast_after[0], Catch::Matchers::WithinAbs(fast_multiplier[0], 1e-9));
    // The purge between the two filaments is what the slice used: 280 at the file's multiplier.
    const std::vector<double> &matrix = bundle.project_config.option<ConfigOptionFloats>("flush_volumes_matrix")->values;
    REQUIRE(matrix.size() == 4);
    const double slicing_multiplier = mode == PrimeVolumeMode::pvmFast ? fast_after[0] : multiplier[0];
    CHECK_THAT(matrix[1] * slicing_multiplier, Catch::Matchers::WithinAbs(280. * file_multiplier, 1e-6));
    CHECK(bundle.project_config.option<ConfigOptionEnum<PrimeVolumeMode>>("prime_volume_mode")->value == mode);
}

TEST_CASE("A printer with no asset packs writes no plugin keys to the config block", "[GCode]")
{
    DynamicPrintConfig config = Test::multifilament_config(1);
    // Both keys are present with their default empty list, as on a printer preset that uses no pack.
    REQUIRE(config.option<ConfigOptionStrings>("printer_asset_plugins", true)->values.empty());
    REQUIRE(config.option<ConfigOptionStrings>("printer_plugins", true)->values.empty());

    const std::string gcode = Test::slice({Test::cube(20.)}, config);
    REQUIRE(gcode.find("; CONFIG_BLOCK_START") != std::string::npos);
    CHECK(gcode.find("; printer_asset_plugins =") == std::string::npos);
    CHECK(gcode.find("; printer_plugins =") == std::string::npos);
}

TEST_CASE("A printer's asset packs and plugin manifest survive the config block round trip", "[GCode]")
{
    DynamicPrintConfig config = Test::multifilament_config(1);
    config.option<ConfigOptionStrings>("printer_asset_plugins", true)->values = {"PEI Plate"};
    config.option<ConfigOptionStrings>("printer_plugins", true)->values =
        {"PackA;11111111-2222-3333-4444-555555555555;PEI Plate"};

    const std::string gcode = Test::slice({Test::cube(20.)}, config);
    // The selectable bed files refer to the pack by id, so the pack names have to travel with them.
    CHECK(gcode.find("; printer_asset_plugins = " + config.opt_serialize("printer_asset_plugins")) != std::string::npos);
    CHECK(gcode.find("; printer_plugins = " + config.opt_serialize("printer_plugins")) != std::string::npos);

    ScopedTemporaryFile file(".gcode");
    {
        std::ofstream os(file.string(), std::ios::binary);
        os << gcode;
        REQUIRE(os.good());
    }

    PresetBundle bundle;
    ConfigSubstitutions substitutions;
    bundle.load_config_model(file.string(), bundle.config_from_gcode(file.string(), ForwardCompatibilitySubstitutionRule::Enable, substitutions));

    const DynamicPrintConfig &printer = bundle.printers.get_edited_preset().config;
    REQUIRE(printer.option<ConfigOptionStrings>("printer_asset_plugins") != nullptr);
    CHECK(printer.option<ConfigOptionStrings>("printer_asset_plugins")->values == std::vector<std::string>{"PEI Plate"});
    REQUIRE(printer.option<ConfigOptionStrings>("printer_plugins") != nullptr);
    CHECK(printer.option<ConfigOptionStrings>("printer_plugins")->values ==
          std::vector<std::string>{"PackA;11111111-2222-3333-4444-555555555555;PEI Plate"});
}

TEST_CASE("Z hop follows the lift settings of the filament printing", "[GCode]")
{
    // One nozzle, two filaments. Filament 2 overrides one lift setting; filament 1 keeps the printer's default,
    // which lifts on every layer.
    auto [key, value] = GENERATE(table<std::string, std::string>({
        {"filament_retract_lift_above", "nil,1"},             // only lift Z above 1 mm
        {"filament_retract_lift_enforce", "nil,Bottom Only"}, // only lift on the first layer
    }));
    const int filament = GENERATE(1, 2);
    CAPTURE(key, filament);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        // each filament its own variant column, as in a real preset
        {"filament_self_index", "1,2"},
        {"filament_extruder_variant", "Direct Drive Standard;Direct Drive Standard"},
        {"z_hop", "0.6"},
        {key, value},
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"enable_prime_tower", 0},
    });
    Print print;
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides(2, {{"extruder", std::to_string(filament)}});
    // Two objects, so every layer travels between them with a retraction.
    Test::init_print({Test::cube(20), Test::cube(20)}, print, model, config, &overrides);

    // The heights of the layers with a move that lifts Z above the layer.
    std::set<double>   lift_layers;
    double             layer_z = 0.;
    std::istringstream lines(Test::gcode(print));
    std::string        line;
    const std::regex   z_word(R"(\bZ([-0-9.]+))");
    while (std::getline(lines, line)) {
        if (line.rfind(";Z:", 0) == 0) {
            layer_z = std::stod(line.substr(3));
            continue;
        }
        // Skip the start G-code, which lifts the nozzle before the first layer.
        if (layer_z <= 0. || (line.rfind("G1 ", 0) != 0 && line.rfind("G0 ", 0) != 0))
            continue;
        const std::string move = line.substr(0, line.find(';'));
        std::smatch       match;
        if (std::regex_search(move, match, z_word) && std::stod(match[1]) > layer_z + 0.3)
            lift_layers.insert(layer_z);
    }

    REQUIRE_FALSE(lift_layers.empty());
    const double first = *lift_layers.begin();
    const double last  = *lift_layers.rbegin();
    if (filament == 1) {
        CHECK(first < 0.2 + EPSILON);
        CHECK(last > 1.);
    } else if (key == "filament_retract_lift_above")
        CHECK(first > 1. - EPSILON);
    else
        CHECK(last < 0.2 + EPSILON);
}

// With lifts enforced on top surfaces only, nothing lifts before a top surface is printed. The
// role of the last fill decides it, and the first travel of the print comes before any fill, so
// that role must start empty rather than hold whatever was in memory. On glibc the test fills new
// memory with the byte of a top solid infill role, so a missing initial value always shows.
TEST_CASE("A lift enforced on top surfaces only never lifts before the first top surface", "[GCode]")
{
    DynamicPrintConfig config = Test::multifilament_config(1, {
        {"filament_retract_lift_enforce", "Top Only"},
        {"z_hop", "0.6"},
        {"retraction_length", "1"},
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
    });
#if defined(__GLIBC__)
    mallopt(M_PERTURB, int(erTopSolidInfill) ^ 0xff);
#endif
    Print print;
    Model model;
    // Two objects, so the first layer travels between them with a retraction.
    Test::init_print({Test::cube(20), Test::cube(20)}, print, model, config);
    const std::string gcode = Test::gcode(print);
#if defined(__GLIBC__)
    mallopt(M_PERTURB, 0);
#endif

    double             layer_z = 0.;
    size_t             first_layer_lifts = 0;
    std::istringstream lines(gcode);
    std::string        line;
    const std::regex   z_word(R"(\bZ([-0-9.]+))");
    while (std::getline(lines, line)) {
        if (line.rfind(";Z:", 0) == 0) {
            layer_z = std::stod(line.substr(3));
            continue;
        }
        if (layer_z <= 0. || layer_z > 0.2 + EPSILON || (line.rfind("G1 ", 0) != 0 && line.rfind("G0 ", 0) != 0))
            continue;
        const std::string move = line.substr(0, line.find(';'));
        std::smatch       match;
        first_layer_lifts += std::regex_search(move, match, z_word) && std::stod(match[1]) > layer_z + 0.3;
    }
    CHECK(layer_z > 0.2); // the print has more than the first layer
    CHECK(first_layer_lifts == 0);
}

// A temperature tower re-targets the hotend at every layer. On a multi-tool printer that
// command has to name the tool printing the tower: a bare M104 goes to whichever tool the
// firmware considers active, which the first-layer M109 right before it already addresses by
// tool index. A single-tool printer keeps the bare form.
TEST_CASE("The temperature tower steps the temperature of the tool printing it", "[GCode][Calib]")
{
    const bool multi_tool = GENERATE(false, true);
    DYNAMIC_SECTION((multi_tool ? "two direct drive tools, the tower on the second one (filament 2 -> T1)" : "one tool")) {
        DynamicPrintConfig config = multi_tool ?
            Test::multifilament_config(2, {
                {"nozzle_diameter", "0.4,0.4"},
                {"printer_extruder_id", "1,2"},
                {"printer_extruder_variant", "Direct Drive Standard,Direct Drive Standard"},
                {"extruder_printable_height", "0,0"},
                {"filament_self_index", "1,2"},
                {"single_extruder_multi_material", 0},
                {"enable_prime_tower", 0},
                {"nozzle_temperature_initial_layer", "230,230"},
                {"nozzle_temperature", "230,230"},
            }) :
            DynamicPrintConfig::full_print_config();
        config.set_deserialize_strict({
            {"skirt_loops", 0},
            {"brim_type", "no_brim"},
            // Without the end G-code's heater-off M104 S0, every temperature command after the
            // first layer change is the tower's.
            {"machine_end_gcode", ""},
        });
        if (multi_tool)
            Test::size_flush_to_nozzles(config);

        const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{"extruder", multi_tool ? 2 : 1}}};
        Print print;
        Model model;
        // A 20 mm cube at the default 0.2 mm layer height is 100 layers, more than ten per band.
        Test::init_print({Test::cube(20)}, print, model, config, &overrides);
        Calib_Params params;
        params.mode  = CalibMode::Calib_Temp_Tower;
        params.start = 230;
        params.end   = 190;
        params.step  = 5;
        print.set_calib_params(params);
        const std::string gcode = Test::gcode(print);

        const size_t layers_begin = gcode.find(";LAYER_CHANGE");
        REQUIRE(layers_begin != std::string::npos);
        const std::regex      temperature_command(R"(^M10[49] S(\d+)(?: T(\d+))?)");
        std::set<int>         temperatures;
        std::set<std::string> tools;
        std::istringstream    stream(gcode.substr(layers_begin));
        for (std::string line; std::getline(stream, line);) {
            std::smatch m;
            if (!std::regex_search(line, m, temperature_command))
                continue;
            temperatures.insert(std::stoi(m[1]));
            tools.insert(m[2].matched ? m[2].str() : "none");
        }
        // Every 5 degree band from the start to the end temperature, and nothing else.
        CHECK(temperatures == std::set<int>{190, 195, 200, 205, 210, 215, 220, 225, 230});
        CHECK(tools == std::set<std::string>{multi_tool ? "1" : "none"});
    }
}

namespace {

constexpr double filament_diameter = 1.75;
constexpr double max_volumetric_speed = 20.;
constexpr double layer_height = 0.2;

// A 20mm cube sliced at 0.2mm layers with volumetric speeds `enabled` and `extra` applied last.
std::string volumetric_speed_gcode(bool enabled, std::initializer_list<ConfigBase::SetDeserializeItem> extra)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        {"enable_volumetric_speeds", enabled ? "1" : "0"},
        {"filament_diameter", filament_diameter},
        {"filament_max_volumetric_speed", max_volumetric_speed},
        {"layer_height", layer_height},
        {"initial_layer_print_height", layer_height},
        {"slow_down_for_layer_cooling", "0"},
        {"slow_down_layers", "0"},
        {"enable_arc_fitting", "0"},
    });
    config.set_deserialize_strict(extra);
    return Test::slice({Test::cube(20.)}, config);
}

// For each extrusion move longer than 1mm of `role` above the first layer: its feed rate (mm/s) and extruded flow (mm³/s).
std::vector<std::pair<double, double>> role_speeds_and_flows(const std::string &gcode, std::string_view role)
{
    const double filament_area = 0.25 * M_PI * filament_diameter * filament_diameter;
    std::vector<std::pair<double, double>> moves;
    bool in_role = false;
    GCodeReader parser;
    parser.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view comment = line.comment();
        if (comment.find("TYPE:") != std::string_view::npos)
            in_role = comment.substr(comment.find("TYPE:") + 5) == role;
        if (in_role && line.extruding(self) && line.dist_XY(self) > 1. && line.new_Z(self) > 1.5 * layer_height) {
            const double speed = line.new_F(self) / Test::MM_PER_MIN;
            moves.emplace_back(speed, line.dist_E(self) * filament_area / line.dist_XY(self) * speed);
        }
    });
    return moves;
}

} // namespace

TEST_CASE("Volumetric speeds print each feature at its configured flow", "[GCode]")
{
    const auto [key, role] = GENERATE(table<std::string, std::string>({
        {"outer_wall_volumetric_flow", "Outer wall"},
        {"inner_wall_volumetric_flow", "Inner wall"},
        {"sparse_infill_volumetric_flow", "Sparse infill"},
        {"internal_solid_infill_volumetric_flow", "Internal solid infill"},
        {"top_surface_volumetric_flow", "Top surface"},
    }));
    INFO(key);
    const double flow = 6.;
    const auto moves = role_speeds_and_flows(volumetric_speed_gcode(true, {{key, flow}}), role);

    REQUIRE_FALSE(moves.empty());
    for (const auto &[speed, extruded_flow] : moves)
        CHECK_THAT(extruded_flow, Catch::Matchers::WithinRel(flow, 0.01));
}

TEST_CASE("A volumetric speed in percent is a share of the filament's max volumetric speed, which caps it", "[GCode]")
{
    const auto [value, expected_flow] = GENERATE(table<std::string, double>({
        {"50%", 0.5 * max_volumetric_speed},
        {"300%", max_volumetric_speed},
        {"40", max_volumetric_speed},
    }));
    INFO(value);
    const auto moves = role_speeds_and_flows(volumetric_speed_gcode(true, {{"outer_wall_volumetric_flow", value}}), "Outer wall");

    REQUIRE_FALSE(moves.empty());
    for (const auto &[speed, extruded_flow] : moves)
        CHECK_THAT(extruded_flow, Catch::Matchers::WithinRel(expected_flow, 0.01));
}

TEST_CASE("Volumetric speeds are ignored while disabled", "[GCode]")
{
    const double outer_wall_speed = 50.;
    const auto moves = role_speeds_and_flows(
        volumetric_speed_gcode(false, {{"outer_wall_speed", outer_wall_speed}, {"outer_wall_volumetric_flow", "2"}}), "Outer wall");

    REQUIRE_FALSE(moves.empty());
    for (const auto &[speed, extruded_flow] : moves)
        CHECK_THAT(speed, Catch::Matchers::WithinRel(outer_wall_speed, 0.001));
}

TEST_CASE("The max external volumetric speed limits outer walls but not inner walls", "[GCode]")
{
    // At 200mm/s both walls would extrude well above the external limit and below the filament limit.
    const double max_external = 5.;
    const std::string gcode = volumetric_speed_gcode(false, {{"filament_max_external_volumetric_speed", max_external},
                                                             {"outer_wall_speed", 200.},
                                                             {"inner_wall_speed", 200.}});
    const auto outer_wall = role_speeds_and_flows(gcode, "Outer wall");
    const auto inner_wall = role_speeds_and_flows(gcode, "Inner wall");

    REQUIRE_FALSE(outer_wall.empty());
    REQUIRE_FALSE(inner_wall.empty());
    for (const auto &[speed, extruded_flow] : outer_wall)
        CHECK_THAT(extruded_flow, Catch::Matchers::WithinRel(max_external, 0.01));
    for (const auto &[speed, extruded_flow] : inner_wall)
        CHECK(extruded_flow > 2. * max_external);
}

TEST_CASE("The max external volumetric speed limits top surfaces only when they are not ironed", "[GCode]")
{
    const auto [ironing_type, limited] = GENERATE(table<std::string, bool>({
        {"no ironing", true},
        {"top", false},
    }));
    INFO(ironing_type);
    const double max_external = 5.;
    const auto moves = role_speeds_and_flows(volumetric_speed_gcode(false, {{"filament_max_external_volumetric_speed", max_external},
                                                                            {"top_surface_speed", 200.},
                                                                            {"ironing_type", ironing_type}}),
                                             "Top surface");

    REQUIRE_FALSE(moves.empty());
    for (const auto &[speed, extruded_flow] : moves) {
        if (limited)
            CHECK_THAT(extruded_flow, Catch::Matchers::WithinRel(max_external, 0.01));
        else
            CHECK(extruded_flow > 2. * max_external);
    }
}

// Resonance avoidance moves an outer wall in the upper half of its band up to the band's top. When the
// volumetric limit keeps the wall below that top, the boost would exceed the limit, so the wall drops to
// the band's bottom instead.
TEST_CASE("Resonance avoidance keeps outer walls within their volumetric speed limit", "[GCode]")
{
    static constexpr double min_avoided = 40., max_avoided = 90.;
    const auto [limit_key, limit, outer_wall_speed, expected_speed] = GENERATE(table<std::string, double, double, double>({
        // 6 mm3/s caps a 0.2 mm wall at about 75-80 mm/s, in the upper half of the band.
        {"filament_max_external_volumetric_speed", 6., 200., min_avoided},
        {"filament_max_volumetric_speed", 6., 200., min_avoided},
        // 10 mm3/s allows the top of the band, so a 75 mm/s wall is still boosted to it.
        {"filament_max_external_volumetric_speed", 10., 75., max_avoided},
    }));
    INFO(limit_key << " = " << limit << ", outer wall " << outer_wall_speed << " mm/s");
    const auto moves = role_speeds_and_flows(volumetric_speed_gcode(false, {{limit_key, limit},
                                                                            {"outer_wall_speed", outer_wall_speed},
                                                                            {"resonance_avoidance", "1"},
                                                                            {"min_resonance_avoidance_speed", min_avoided},
                                                                            {"max_resonance_avoidance_speed", max_avoided}}),
                                             "Outer wall");

    REQUIRE_FALSE(moves.empty());
    for (const auto &[speed, extruded_flow] : moves) {
        CHECK(extruded_flow <= limit * 1.01);
        CHECK_THAT(speed, Catch::Matchers::WithinAbs(expected_speed, 0.5));
    }
}

TEST_CASE("The layer count leaves out layers that print nothing", "[GCode][Regression]")
{
    const std::string sequence = GENERATE(as<std::string>{}, "by layer", "by object");
    CAPTURE(sequence);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({{"print_sequence", sequence},
                                   {"layer_height", 0.2},
                                   {"initial_layer_print_height", 0.2},
                                   {"wall_generator", "classic"},
                                   {"detect_thin_wall", false},
                                   {"extruder_clearance_radius", 20},
                                   {"machine_start_gcode", ";TOTAL_LAYERS=[total_layer_count]\n"}});
    Print print;
    Model model;
    // The top layer of each 10 mm cone slices to a circle 0.2 mm wide, too narrow for a wall, so it prints nothing.
    Slic3r::Test::init_print({make_cone(10., 10.), make_cone(10., 10.)}, print, model, config, nullptr, false);
    model.objects[0]->instances.front()->set_offset(Vec3d(60., 100., 0.));
    model.objects[1]->instances.front()->set_offset(Vec3d(140., 100., 0.));
    print.apply(model, config);
    const std::string gcode = Slic3r::Test::gcode(print);

    long layer_changes = 0;
    long placeholder   = -1;
    long trailer       = -1;
    std::istringstream lines(gcode);
    for (std::string line; std::getline(lines, line);) {
        if (line.rfind(";LAYER_CHANGE", 0) == 0)
            ++layer_changes;
        else if (line.rfind(";TOTAL_LAYERS=", 0) == 0)
            placeholder = std::stol(line.substr(14));
        else if (line.rfind("; total layers count = ", 0) == 0)
            trailer = std::stol(line.substr(23));
    }
    const long object_layers = long(print.objects().front()->layer_count()) * (sequence == "by object" ? 2 : 1);
    REQUIRE(layer_changes > 0);
    REQUIRE(layer_changes < object_layers);
    CHECK(placeholder == layer_changes);
    CHECK(trailer == layer_changes);
}

TEST_CASE("Layer changes leave no fan speed marker in the G-code", "[GCode][Regression]")
{
    // Nothing reads the marker that Bambu Studio's cooling buffer took out again.
    const std::string gcode = Test::slice({ Test::cube(5) }, DynamicPrintConfig::full_print_config());
    CHECK(gcode.find("_SET_FAN_SPEED_CHANGING_LAYER") == std::string::npos);
}

TEST_CASE("A filament change lifts the way the Z hop type says", "[GCode][Regression]")
{
    // Without a prime tower GCode::set_extruder() changes the filament, here between two objects printed one by one.
    const std::string z_hop_type = GENERATE(as<std::string>{}, "Normal Lift", "Slope Lift", "Spiral Lift");
    CAPTURE(z_hop_type);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        { "z_hop_types",        z_hop_type },
        { "z_hop",              0.4 },
        { "gcode_comments",     1 },
        // Around the objects, which are not arranged, so a spiral lift fits.
        { "printable_area",     "-100x-100,100x-100,100x100,-100x100" },
        { "enable_prime_tower", 0 },
        { "print_sequence",     "by object" },
        { "skirt_loops",        0 },
        { "brim_type",          "no_brim" },
    });
    const std::string gcode = Test::slice_with_object_overrides({ Test::cube(20), Test::cube(20) }, config,
        { {}, { { "outer_wall_filament_id", "2" }, { "inner_wall_filament_id", "2" } } });
    // The G-code writer comments every spiral lift it writes.
    const bool spiral = gcode.find("spiral lift Z") != std::string::npos;
    CHECK(spiral == (z_hop_type == "Spiral Lift"));
}

TEST_CASE("The travel to the next object keeps the height a filament change lifted to", "[GCode][Regression]")
{
    const int    cube_size         = 20;
    const double z_hop             = 0.4;
    const int    change_gcode_lift = GENERATE(3, 0);
    CAPTURE(change_gcode_lift);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        { "z_hop",                 z_hop },
        { "enable_prime_tower",    0 },
        { "print_sequence",        "by object" },
        { "skirt_loops",           0 },
        { "brim_type",             "no_brim" },
        { "change_filament_gcode", "G1 Z{max_layer_z + " + std::to_string(change_gcode_lift) + "} ; filament change lift" },
    });
    const std::string gcode = Test::slice_with_object_overrides({ Test::cube(cube_size), Test::cube(cube_size) }, config,
        { {}, { { "extruder", "2" } } });

    // Track the Z written between the last filament change and the first XY move after it.
    double z_before_travel = -1.;
    bool   travelled       = true;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &, const GCodeReader::GCodeLine &line) {
        if (!line.cmd_is("G1"))
            return;
        if (line.comment().find("filament change lift") != std::string_view::npos) {
            z_before_travel = -1.;
            travelled       = false;
        } else if (!travelled) {
            if (line.has_x() || line.has_y())
                travelled = true;
            else if (line.has_z())
                z_before_travel = line.z();
        }
    });
    REQUIRE(travelled);
    CHECK(z_before_travel >= cube_size + std::max<double>(change_gcode_lift, z_hop) - EPSILON);
}

TEST_CASE("A timelapse frame on a bed slinger lifts straight up with slope lift", "[GCode][Regression]")
{
    // A bed slinger with Timelapse G-code takes a frame every layer, after a lift with no travel.
    const std::string gcode = Test::slice({ Test::cube(20) }, {
        { "z_hop_types",       "Slope Lift" },
        { "z_hop",             0.4 },
        { "gcode_comments",    1 },
        { "printer_structure", "i3" },
        { "timelapse_type",    "0" },
        { "time_lapse_gcode",  ";timelapse frame" },
        // Around the object, which is not arranged, so a spiral lift fits.
        { "printable_area",    "-100x-100,100x-100,100x100,-100x100" },
    });
    REQUIRE(gcode.find(";timelapse frame") != std::string::npos);
    CHECK(gcode.find("spiral lift Z") == std::string::npos);
}

// A bed-slinger Klipper printer with one nozzle that is not Bambu's, in Traditional timelapse, retracting at layer
// changes, with `filaments` filaments; `extra` changes any of it. Without a time_lapse_gcode it keeps OrcaSlicer's own.
static DynamicPrintConfig timelapse_printer_config(const std::optional<std::string> &time_lapse_gcode,
                                                   const std::vector<std::pair<std::string, std::string>> &extra = {},
                                                   unsigned int filaments = 1)
{
    DynamicPrintConfig config = Test::multifilament_config(filaments, {
        { "gcode_flavor",                "klipper" },
        { "printer_structure",           "i3" },
        { "timelapse_type",              "0" },
        { "retract_when_changing_layer", "1" },
        { "layer_height",                "0.2" },
        { "initial_layer_print_height",  "0.2" },
        { "skirt_loops",                 "0" },
        { "brim_type",                   "no_brim" },
    });
    for (const auto &[key, value] : extra)
        config.set_deserialize_strict(key, value);
    if (time_lapse_gcode)
        config.option<ConfigOptionString>("time_lapse_gcode", true)->value = *time_lapse_gcode;
    return config;
}

struct TimelapseSlice
{
    // Without the settings block, which differs whenever a setting does, the M73 progress lines, which follow the
    // print time estimate, and the header's clock time.
    std::string gcode;
    // The slice's warnings.
    std::set<std::string> warnings;
};

// One copy of `mesh` per entry of `extruders`, each printed with that extruder, or one copy with the default.
static TimelapseSlice slice_timelapse(const DynamicPrintConfig &config, const TriangleMesh &mesh = Test::cube(10.),
                                      const std::vector<std::string> &extruders = {})
{
    const ScopedEnvVar epoch("ORCA_SOURCE_DATE_EPOCH", "1000000000");
    std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides;
    for (const std::string &extruder : extruders)
        overrides.push_back({ { "extruder", extruder } });
    Print print;
    Model model;
    Test::init_print(std::vector<TriangleMesh>(std::max<size_t>(extruders.size(), 1), mesh), print, model, config,
                     overrides.empty() ? nullptr : &overrides);
    GCodeProcessorResult result;
    std::string gcode = Test::gcode(print, &result);
    const size_t begin = gcode.find("; CONFIG_BLOCK_START");
    const size_t end   = gcode.find("; CONFIG_BLOCK_END");
    REQUIRE(begin != std::string::npos);
    REQUIRE(end != std::string::npos);
    gcode.erase(begin, end - begin);
    std::string kept;
    std::istringstream in(gcode);
    for (std::string line; std::getline(in, line);)
        if (line.rfind("M73 ", 0) != 0 && line.rfind("; generated by ", 0) != 0)
            kept += line + "\n";
    std::set<std::string> warnings;
    for (const auto &warning : result.warnings)
        warnings.insert(warning.msg);
    return { std::move(kept), std::move(warnings) };
}

TEST_CASE("A frame line that writes nothing on a layer prints as if the field were empty", "[GCode][Timelapse]")
{
    // A bed slinger takes its frame after the walls, or at the layer's end on a thin wall, where it also warns that
    // a traditional timelapse cannot be taken; any other printer at the layer change; in Smooth the frame would also
    // leave the head where the next travel starts.
    const auto [what, extra, thin_wall] = GENERATE(table<const char *, std::vector<std::pair<std::string, std::string>>, bool>({
        { "bed slinger", {}, false },
        { "bed slinger, thin wall", {}, true },
        { "bed slinger in spiral vase", { { "spiral_mode", "1" }, { "wall_loops", "1" }, { "top_shell_layers", "0" },
                                          { "sparse_infill_density", "0%" } }, false },
        { "corexy", { { "printer_structure", "corexy" } }, false },
        { "corexy in Smooth", { { "printer_structure", "corexy" }, { "timelapse_type", "1" }, { "enable_prime_tower", "1" },
                                { "wipe_tower_x", "130" }, { "wipe_tower_y", "140" } }, false } }));
    const std::string  line = "{if layer_num < 0}TIMELAPSE_FRAME{endif}";
    const TriangleMesh mesh = thin_wall ? make_cube(10., 1., 10.) : Test::cube(10.);
    const TimelapseSlice now   = slice_timelapse(timelapse_printer_config(line, extra), mesh);
    const TimelapseSlice empty = slice_timelapse(timelapse_printer_config("", extra), mesh);
    INFO(what);
    CHECK(now.gcode == empty.gcode);
    CHECK(now.warnings == empty.warnings);
}

// A two-tool Klipper printer with a prime tower and the given Timelapse G-code.
static DynamicPrintConfig two_tool_timelapse_config(const std::optional<std::string> &time_lapse_gcode)
{
    const std::vector<std::pair<std::string, std::string>> two_tools = {
        { "printer_structure",         "corexy" },
        { "nozzle_diameter",           "0.4,0.4" },
        { "printer_extruder_id",       "1,2" },
        { "printer_extruder_variant",  "Direct Drive Standard,Direct Drive Standard" },
        { "extruder_printable_height", "0,0" },
        { "filament_self_index",       "1,2" },
        { "physical_extruder_map",     "0,1" },
        { "enable_prime_tower",        "1" },
        { "wipe_tower_x",              "130" },
        { "wipe_tower_y",              "140" } };
    DynamicPrintConfig config = timelapse_printer_config(time_lapse_gcode, two_tools, 2);
    Test::size_flush_to_nozzles(config);
    return config;
}

// The tools in use on each layer of `gcode`, in the order they print.
static std::vector<std::vector<std::string>> tools_by_layer(const std::string &gcode)
{
    std::vector<std::vector<std::string>> layers;
    std::istringstream in(gcode);
    for (std::string line; std::getline(in, line);) {
        if (line.rfind(";LAYER_CHANGE", 0) == 0)
            layers.emplace_back();
        else if (!layers.empty() && line.size() > 1 && line[0] == 'T' && std::isdigit(static_cast<unsigned char>(line[1])))
            layers.back().push_back(line.substr(0, line.find_first_of(" ;")));
    }
    return layers;
}

TEST_CASE("A multi-tool printer's frame line that writes nothing on a layer prints as if the field were empty", "[GCode][Timelapse]")
{
    // Two cubes print with one tool each: every layer changes tool once.
    const TimelapseSlice now   = slice_timelapse(two_tool_timelapse_config("{if layer_num < 0}TIMELAPSE_FRAME{endif}"), Test::cube(10.), { "1", "2" });
    const TimelapseSlice empty = slice_timelapse(two_tool_timelapse_config(""), Test::cube(10.), { "1", "2" });
    for (const std::vector<std::string> &tools : tools_by_layer(empty.gcode))
        REQUIRE(tools.size() == 1);
    CHECK(now.gcode == empty.gcode);
}

TEST_CASE("A multi-tool printer's frame line that reads the tool in use is placed on every layer", "[GCode][Timelapse]")
{
    // A frame is placed while the most-used tool is in use, which may not be the tool a layer starts with: the line
    // is placed as one that also reads the frame position, which is never judged ahead.
    const std::string    tool     = "{if curr_physical_extruder_id == most_used_physical_extruder_id}TIMELAPSE_FRAME{endif}";
    const std::string    position = "{if timelapse_pos_x > -100000 and curr_physical_extruder_id == most_used_physical_extruder_id}TIMELAPSE_FRAME{endif}";
    const TimelapseSlice now      = slice_timelapse(two_tool_timelapse_config(tool), Test::cube(10.), { "1", "2" });
    const TimelapseSlice placed   = slice_timelapse(two_tool_timelapse_config(position), Test::cube(10.), { "1", "2" });
    for (const std::vector<std::string> &tools : tools_by_layer(placed.gcode))
        REQUIRE(tools.size() == 1);
    REQUIRE(now.gcode.find("TIMELAPSE_FRAME") != std::string::npos);
    CHECK(now.gcode == placed.gcode);
}

TEST_CASE("A frame line that reads where its frame goes is placed on every layer", "[GCode][Timelapse]")
{
    // The frame position is known only where the frame is placed, so the line is placed, with its retraction, even
    // where it writes nothing.
    const std::string    line  = "{if timelapse_pos_x < -100000}TIMELAPSE_FRAME{endif}";
    const TimelapseSlice now   = slice_timelapse(timelapse_printer_config(line));
    const TimelapseSlice empty = slice_timelapse(timelapse_printer_config(""));
    CHECK(now.gcode.find("TIMELAPSE_FRAME") == std::string::npos);
    CHECK(now.gcode != empty.gcode);
}

// How many lines of `gcode` start with `prefix`.
static size_t count_lines_starting(const std::string &gcode, const std::string &prefix)
{
    size_t count = 0;
    std::istringstream in(gcode);
    for (std::string line; std::getline(in, line);)
        count += line.rfind(prefix, 0) == 0;
    return count;
}

// `gcode` without its frame blocks and blank lines.
static std::string without_frame_blocks(const std::string &gcode)
{
    const std::set<std::string> frame_block = { "; SKIPPABLE_START", "; SKIPTYPE: timelapse", "; SKIPPABLE_END" };
    std::string        kept;
    std::istringstream in(gcode);
    for (std::string line; std::getline(in, line);)
        if (!line.empty() && line.rfind("M971", 0) != 0 && frame_block.count(line) == 0)
            kept += line + "\n";
    return kept;
}

TEST_CASE("OrcaSlicer's own Timelapse G-code parks a Smooth frame at every layer of a Klipper printer with one nozzle", "[GCode][Timelapse]")
{
    const std::string own = slice_timelapse(timelapse_printer_config(std::nullopt, {
        { "printer_structure", "corexy" }, { "timelapse_type", "1" }, { "enable_prime_tower", "1" },
        { "wipe_tower_x", "130" }, { "wipe_tower_y", "140" } })).gcode;
    // A 10 mm cube in 0.2 mm layers: one frame a layer.
    CHECK(count_lines_starting(own, "M971 M1 X") == 50);
}

TEST_CASE("OrcaSlicer's own Timelapse G-code takes a Traditional frame at every layer of a Klipper printer and moves nothing for it", "[GCode][Timelapse]")
{
    const std::vector<std::pair<std::string, std::string>> corexy = { { "printer_structure", "corexy" } };
    const std::string own = slice_timelapse(timelapse_printer_config(std::nullopt, corexy)).gcode;
    // A 10 mm cube in 0.2 mm layers: one frame a layer.
    CHECK(count_lines_starting(own, "M971 M0") == 50);
    CHECK(without_frame_blocks(own) == without_frame_blocks(slice_timelapse(timelapse_printer_config("", corexy)).gcode));
}

TEST_CASE("OrcaSlicer's own Timelapse G-code places nothing with the timelapse disabled", "[GCode][Timelapse]")
{
    const std::string printer_structure = GENERATE("i3", "corexy");
    const std::vector<std::pair<std::string, std::string>> extra = { { "printer_structure", printer_structure }, { "timelapse_type", "-1" } };
    const TimelapseSlice own   = slice_timelapse(timelapse_printer_config(std::nullopt, extra));
    const TimelapseSlice empty = slice_timelapse(timelapse_printer_config("", extra));
    INFO(printer_structure);
    CHECK(own.gcode == empty.gcode);
    CHECK(own.warnings == empty.warnings);
}

TEST_CASE("OrcaSlicer's own Timelapse G-code takes a vase print's frame where the head is at every layer and adds nothing else", "[GCode][Timelapse]")
{
    // On a bed slinger too, with no warning that its timelapse is not taken, and on a printer with two tools, whose
    // other frames go within a layer after a retraction.
    const auto row = GENERATE(table<const char *, const char *, int>({
        { "corexy",      "corexy", 1 },
        { "bed slinger", "i3",     1 },
        { "two tools",   "corexy", 2 } }));
    const char *const what = std::get<0>(row), *const printer_structure = std::get<1>(row);
    const int         tools = std::get<2>(row);
    const auto vase_config = [&](const std::optional<std::string> &time_lapse_gcode) {
        DynamicPrintConfig config = tools == 2 ? two_tool_timelapse_config(time_lapse_gcode) : timelapse_printer_config(time_lapse_gcode);
        config.set_deserialize_strict({ { "printer_structure", printer_structure }, { "timelapse_type", "0" },
                                        { "spiral_mode", "1" }, { "wall_loops", "1" }, { "top_shell_layers", "0" },
                                        { "sparse_infill_density", "0%" }, { "enable_prime_tower", "0" } });
        return config;
    };
    const TimelapseSlice own   = slice_timelapse(vase_config(std::nullopt));
    const TimelapseSlice empty = slice_timelapse(vase_config(""));
    INFO(what);
    // One frame a layer, and nothing else: no retraction or move of its own.
    const size_t layers = count_lines_starting(own.gcode, ";LAYER_CHANGE");
    REQUIRE(layers > 0);
    CHECK(count_lines_starting(own.gcode, "M971 M0 D0") == layers);
    CHECK(count_lines_starting(own.gcode, "M971") == layers);
    CHECK(without_frame_blocks(own.gcode) == without_frame_blocks(empty.gcode));
    CHECK(own.warnings == empty.warnings);
    CHECK(own.warnings.count(NOT_GENERATE_TIMELAPSE) == 0);
}

TEST_CASE("OrcaSlicer's own Timelapse G-code takes a frame at every layer of a Klipper tool changer", "[GCode][Timelapse]")
{
    // Two cubes print with one tool each: every layer changes tool once, and takes one frame.
    const auto [timelapse_type, frame] = GENERATE(table<const char *, const char *>({ { "0", "M971 M0" }, { "1", "M971 M1 X" } }));
    DynamicPrintConfig config = two_tool_timelapse_config(std::nullopt);
    config.set_deserialize_strict("timelapse_type", timelapse_type);
    const std::string own = slice_timelapse(config, Test::cube(10.), { "1", "2" }).gcode;
    INFO(frame);
    CHECK(count_lines_starting(own, frame) == 50);
    CHECK(count_lines_starting(own, "M971") == 50);
}

TEST_CASE("First-layer bounds are retained from G-code generation and cover printed features", "[GCode][Regression]")
{
    const std::string feature = GENERATE(as<std::string>{}, "model", "skirt", "brim", "support", "tower",
                                        "PA line", "PA pattern");
    CAPTURE(feature);
    const bool tower = feature == "tower";
    DynamicPrintConfig config = Test::multifilament_config(tower ? 2 : 1, {
        { "printable_area", "-100x-100,100x-100,100x100,-100x100" },
        { "initial_layer_print_height", 0.2 },
        { "layer_height", 0.2 },
        { "skirt_loops", feature == "skirt" ? 1 : 0 },
        // Print::has_skirt() checks height, even when there are no loops.
        { "skirt_height", feature == "skirt" ? 1 : 0 },
        { "skirt_distance", feature == "skirt" ? 5 : 0 },
        { "brim_type", feature == "brim" ? "outer_only" : "no_brim" },
        { "brim_width", feature == "brim" ? 5 : 0 },
        { "enable_support", feature == "support" },
        { "support_type", "normal(auto)" },
        { "enable_prime_tower", tower },
        { "machine_start_gcode",
          ";FLMIN:{first_layer_print_min[0]},{first_layer_print_min[1]}\n"
          ";FLMAX:{first_layer_print_max[0]},{first_layer_print_max[1]}\n" },
    });
    if (tower)
        config.set_deserialize_strict({
            { "sparse_infill_filament_id", 1 },
            { "internal_solid_filament_id", 1 },
            { "top_surface_filament_id", 1 },
            { "bottom_surface_filament_id", 1 },
            { "outer_wall_filament_id", 2 },
            { "inner_wall_filament_id", 2 },
            { "wipe_tower_x", 50 },
            { "wipe_tower_y", 50 },
        });

    TriangleMesh mesh = make_cube(10, 10, 10);
    if (feature == "support") {
        // A 30 mm cap on a 10 mm stem requires supports outside the first-layer object.
        mesh.translate(10, 10, 0);
        TriangleMesh cap = make_cube(30, 30, 2);
        cap.translate(0, 0, 10);
        mesh.merge(cap);
    }
    Print print;
    Model model;
    Test::init_print({mesh}, print, model, config);
    if (tower)
        print.apply(model, config); // See test_wipe_tower.cpp: keep the tower after filament assignment.
    if (feature == "PA line" || feature == "PA pattern") {
        Calib_Params params;
        params.mode = feature == "PA line" ? CalibMode::Calib_PA_Line : CalibMode::Calib_PA_Pattern;
        params.start = 0.;
        params.end = 0.02;
        params.step = 0.002;
        params.print_numbers = false;
        print.set_calib_params(params);
    }

    GCodeProcessorResult result;
    const std::string gcode = Test::gcode(print, &result);
    REQUIRE(result.first_layer_print_bbox.has_value());
    const BoundingBoxf& bbox = *result.first_layer_print_bbox;
    const auto check_marker = [&gcode](const std::string& tag, const Vec2d& expected) {
        const auto pos = gcode.find(tag);
        REQUIRE(pos != std::string::npos);
        std::istringstream line(gcode.substr(pos + tag.size()));
        double x = 0., y = 0.;
        char comma = 0;
        REQUIRE(bool(line >> x >> comma >> y));
        REQUIRE(comma == ',');
        CHECK_THAT(x, Catch::Matchers::WithinAbs(expected.x(), 1e-3));
        CHECK_THAT(y, Catch::Matchers::WithinAbs(expected.y(), 1e-3));
    };
    check_marker(";FLMIN:", bbox.min);
    check_marker(";FLMAX:", bbox.max);

    if (feature == "PA pattern") {
        // The existing calibration placeholders inset the configured bed by 25 mm.
        CHECK_THAT(bbox.min.x(), Catch::Matchers::WithinAbs(-75., 1e-3));
        CHECK_THAT(bbox.min.y(), Catch::Matchers::WithinAbs(-75., 1e-3));
        CHECK_THAT(bbox.max.x(), Catch::Matchers::WithinAbs(75., 1e-3));
        CHECK_THAT(bbox.max.y(), Catch::Matchers::WithinAbs(75., 1e-3));
    } else if (feature == "PA line") {
        CHECK_THAT(bbox.min.y(), Catch::Matchers::WithinAbs(-75., 1e-3));
        CHECK_THAT(bbox.max.y(), Catch::Matchers::WithinAbs(75., 1e-3));
        CHECK(bbox.size().x() > 10.);
    } else {
        // Check the actual first-layer extrusion endpoints, not the hull used to compute bbox.
        // Require the requested feature to be present so an empty feature cannot pass.
        bool found = false;
        for (const auto& move : result.moves) {
            if (move.type != EMoveType::Extrude || move.layer_id != 0)
                continue;
            const auto role = move.extrusion_role;
            const bool matches = feature == "model" ? role == erExternalPerimeter :
                                 feature == "skirt" ? role == erSkirt :
                                 feature == "brim" ? role == erBrim :
                                 feature == "support" ? is_support(role) : role == erWipeTower;
            if (!matches)
                continue;
            found = true;
            CHECK(move.position.x() >= bbox.min.x() - 0.05);
            CHECK(move.position.y() >= bbox.min.y() - 0.05);
            CHECK(move.position.x() <= bbox.max.x() + 0.05);
            CHECK(move.position.y() <= bbox.max.y() + 0.05);
        }
        REQUIRE(found);
        if (feature == "model")
            CHECK_THAT(bbox.size().x(), Catch::Matchers::WithinAbs(10., 0.05));
        else
            CHECK(bbox.size().x() > 10.);
    }
}

TEST_CASE("First-layer bounds survive replay and assignment but not reset", "[GCode][Regression]")
{
    Print print;
    Model model;
    Test::init_print({Test::cube(10)}, print, model, {
        { "skirt_loops", 0 }, { "brim_type", "no_brim" },
    });
    ScopedTemporaryFile temp(".gcode");
    print.process();
    GCodeProcessorResult result;
    print.export_gcode(temp.string(), &result);
    REQUIRE(result.first_layer_print_bbox.has_value());
    const BoundingBoxf expected = *result.first_layer_print_bbox;
    print.export_gcode_from_previous_file(temp.string(), &result);

    GCodeProcessorResult copy;
    copy = result;
    GCodeProcessorResult moved;
    moved = std::move(copy);
    REQUIRE(moved.first_layer_print_bbox.has_value());
    CHECK_THAT(moved.first_layer_print_bbox->min.x(), Catch::Matchers::WithinAbs(expected.min.x(), 1e-9));
    CHECK_THAT(moved.first_layer_print_bbox->min.y(), Catch::Matchers::WithinAbs(expected.min.y(), 1e-9));
    CHECK_THAT(moved.first_layer_print_bbox->max.x(), Catch::Matchers::WithinAbs(expected.max.x(), 1e-9));
    CHECK_THAT(moved.first_layer_print_bbox->max.y(), Catch::Matchers::WithinAbs(expected.max.y(), 1e-9));
    moved.reset();
    CHECK_FALSE(moved.first_layer_print_bbox.has_value());
}

// The small support perimeter settings change the speed of supports, which belong to the object, so an object's own
// values apply to its supports.
TEST_CASE("An object's small support perimeter settings set the speed of its supports", "[GCode]")
{
    // A raft under a 20 mm cube is all support. The print leaves small support perimeters off. The object counts every
    // support extrusion as small, since 2π × 1000 mm is far longer than any of them, and prints it at 7 mm/s instead of
    // the 40 mm/s support speed. Cooling, the volumetric limit, volumetric speeds and support ironing would change the
    // speed or the extrusions on their own, so they are off.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "raft_layers",                       3 },
        { "layer_height",                      0.2 },
        { "initial_layer_print_height",        0.2 },
        { "support_speed",                     "40" },
        { "support_interface_speed",           "40" },
        { "small_support_perimeter_threshold", "0" },
        { "small_support_perimeter_speed",     "20" },
        { "slow_down_for_layer_cooling",       "0" },
        { "slow_down_layers",                  0 },
        { "filament_max_volumetric_speed",     "100" },
        { "enable_volumetric_speeds",          0 },
        { "support_ironing",                   0 },
        { "skirt_loops",                       0 },
    });
    const std::string gcode = Test::slice_with_object_overrides({ Test::cube(20) }, config,
        { { { "small_support_perimeter_threshold", "1000" }, { "small_support_perimeter_speed", "7" } } });

    // The first layer prints at the first layer speeds, so the support extrusions above it are the ones to check.
    std::vector<double> feed_rates;
    bool support = false;
    GCodeReader parser;
    parser.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view comment = line.comment();
        if (comment.find("FEATURE:") != std::string_view::npos || comment.find("TYPE:") != std::string_view::npos)
            support = comment.find("Support") != std::string_view::npos;
        if (support && line.extruding(self) && line.dist_XY(self) > 0. && self.z() > 0.21)
            feed_rates.push_back(line.new_F(self));
    });

    REQUIRE(! feed_rates.empty());
    for (const double feed_rate : feed_rates)
        CHECK_THAT(feed_rate, Catch::Matchers::WithinAbs(7. * 60., 0.01));
}

// The config for the overhang_totally_speed tests, with the bridge speed at 25 and the 75-87% overhang speed at 12.
static DynamicPrintConfig overhang_totally_speed_config(const std::string &totally_speed, bool overhang_speed)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height", "0.2" },
        { "initial_layer_print_height", "0.2" },
        { "wall_loops", "2" },
        { "detect_overhang_wall", "1" },
        { "enable_overhang_speed", overhang_speed ? "1" : "0" },
        { "slowdown_for_curled_perimeters", "0" },
        { "overhang_4_4_speed", "12" },
        { "overhang_totally_speed", totally_speed },
        { "bridge_speed", "25" },
        { "outer_wall_speed", "60" },
        { "inner_wall_speed", "60" },
        { "filament_max_volumetric_speed", "100" },
        { "slow_down_for_layer_cooling", "0" },
        { "wipe", "0" },
        { "machine_start_gcode", "" },
        { "machine_end_gcode", "" },
    });
    return config;
}

// A 10 x 10 mm plate on a 2 x 2 mm pillar: the walls of the plate's first layer are square loops in mid air,
// overhang walls that are not straight lines.
static TriangleMesh plate_on_small_pillar()
{
    TriangleMesh mesh  = make_cube(2., 2., 1.);
    TriangleMesh plate = make_cube(10., 10., 0.6);
    plate.translate(-4.f, -4.f, 1.f);
    mesh.merge(plate);
    return mesh;
}

// The speeds of the overhang walls in the G-code, rounded to mm/s.
static std::set<int> overhang_wall_speeds(const std::string &output, const DynamicPrintConfig &config)
{
    const std::string &role_tag = GCodeProcessor::reserved_tag(GCodeProcessor::ETags::Role, false);
    ExtrusionRole role = erNone;
    std::set<int> speeds;
    GCodeReader parser;
    parser.apply_config(config);
    parser.parse_buffer(output, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.comment().find(role_tag) == 0)
            role = ExtrusionEntity::string_to_role(line.comment().substr(role_tag.size()));
        if (role == erOverhangPerimeter && line.extruding(self) && line.dist_XY(self) > EPSILON)
            speeds.insert(int(std::lround(self.f() / 60.)));
    });
    return speeds;
}

static std::set<int> overhang_wall_speeds(const TriangleMesh &mesh, const DynamicPrintConfig &config)
{
    return overhang_wall_speeds(Test::slice({ mesh }, config), config);
}

// A 20 x 20 mm plate on an L-shaped base, with one 10 x 10 mm corner in mid air at x and y from 10 to 20.
static TriangleMesh plate_with_corner_in_air()
{
    TriangleMesh mesh  = make_cube(20., 10., 1.);
    TriangleMesh side  = make_cube(10., 10., 1.);
    TriangleMesh plate = make_cube(20., 20., 0.6);
    side.translate(0.f, 10.f, 0.f);
    plate.translate(0.f, 0.f, 1.f);
    mesh.merge(side);
    mesh.merge(plate);
    return mesh;
}

TEST_CASE("A fully overhanging wall that is not straight prints at overhang_totally_speed", "[GCode]")
{
    const std::string totally_speed  = GENERATE("0", "7", "10%");
    const bool        overhang_speed = GENERATE(false, true);
    CAPTURE(totally_speed, overhang_speed);
    const std::set<int> speeds = overhang_wall_speeds(plate_on_small_pillar(), overhang_totally_speed_config(totally_speed, overhang_speed));

    // 0, or overhang speeds off, keeps the bridge speed. 10% is of the 60 mm/s wall speed.
    const int expected = ! overhang_speed || totally_speed == "0" ? 25 : totally_speed == "7" ? 7 : 6;
    CHECK(speeds == std::set<int>{ expected });
}

TEST_CASE("A fully overhanging corner prints at overhang_totally_speed wherever its loop starts", "[GCode]")
{
    // A 20 x 20 mm plate on an L-shaped base, with one 10 x 10 mm corner in mid air. The seam or the start of an
    // Arachne loop can cut the corner's L-shaped overhang into two straight halves.
    const std::string generator = GENERATE("classic", "arachne");
    const std::string seam      = GENERATE("aligned", "back");
    const int         angle     = GENERATE(0, 45, 90, 180, 270);
    CAPTURE(generator, seam, angle);
    DynamicPrintConfig config = overhang_totally_speed_config("7", true);
    config.set_deserialize_strict({ { "wall_generator", generator }, { "seam_position", seam } });
    TriangleMesh mesh = plate_with_corner_in_air();
    mesh.rotate_z(float(angle * M_PI / 180.));
    CHECK(overhang_wall_speeds(mesh, config) == std::set<int>{ 7 });
}

TEST_CASE("A fully overhanging corner prints at overhang_totally_speed with a seam painted on it", "[GCode]")
{
    // The seam placer keeps an automatic seam off overhangs, but a painted one cuts the corner's overhang in two.
    const std::string generator = GENERATE("classic", "arachne");
    CAPTURE(generator);
    DynamicPrintConfig config = overhang_totally_speed_config("7", true);
    config.set_deserialize_strict({ { "wall_generator", generator } });
    const TriangleMesh mesh = plate_with_corner_in_air();
    Print print;
    Model model;
    Test::init_print({ mesh }, print, model, config);
    // Paint the plate's two sides that meet at the corner.
    ModelVolume &volume = *model.objects.front()->volumes.front();
    TriangleSelector selector(volume.mesh());
    for (size_t idx = 0; idx < mesh.its.indices.size(); ++idx) {
        bool x_side = true, y_side = true, plate = true;
        for (int corner = 0; corner < 3; ++corner) {
            const Vec3f &vertex = mesh.its.vertices[mesh.its.indices[idx][corner]];
            x_side = x_side && std::abs(vertex.x() - 20.f) < 1e-4f;
            y_side = y_side && std::abs(vertex.y() - 20.f) < 1e-4f;
            plate  = plate && vertex.z() > 1.f - 1e-4f;
        }
        if (plate && (x_side || y_side))
            selector.set_facet(int(idx), EnforcerBlockerType::ENFORCER);
    }
    volume.seam_facets.set(selector);
    DynamicPrintConfig full_config = DynamicPrintConfig::full_print_config();
    full_config.apply(config);
    full_config.set_key_value("gcode_comments", new ConfigOptionBool(true));
    print.apply(model, full_config);
    CHECK(overhang_wall_speeds(Test::gcode(print), config) == std::set<int>{ 7 });
}

TEST_CASE("overhang_totally_speed uses the reference wall speed of the other overhang speeds", "[GCode]")
{
    SECTION("With Slow down for curled perimeters, it is limited to the 75-87% speed") {
        const std::string totally_speed = GENERATE("7", "20");
        CAPTURE(totally_speed);
        DynamicPrintConfig config = overhang_totally_speed_config(totally_speed, true);
        config.set_deserialize_strict({ { "slowdown_for_curled_perimeters", "1" } });
        CHECK(overhang_wall_speeds(plate_on_small_pillar(), config) == std::set<int>{ totally_speed == "7" ? 7 : 12 });
    }
    SECTION("It is never faster than the wall speed") {
        CHECK(overhang_wall_speeds(plate_on_small_pillar(), overhang_totally_speed_config("100", true)) == std::set<int>{ 60 });
    }
    SECTION("A percentage is of the wall speed after the volumetric limit") {
        // The filament limits the 60 mm/s walls to far less, so 50% is half the speed at 100%.
        auto speed_at = [](const std::string &totally_speed) {
            DynamicPrintConfig config = overhang_totally_speed_config(totally_speed, true);
            config.set_deserialize_strict({ { "filament_max_volumetric_speed", "2" } });
            const std::set<int> speeds = overhang_wall_speeds(plate_on_small_pillar(), config);
            REQUIRE(speeds.size() == 1);
            return *speeds.begin();
        };
        const int full = speed_at("100%");
        CAPTURE(full);
        REQUIRE(full < 30);
        CHECK(std::abs(speed_at("50%") - full / 2.) <= 1.);
    }
}

TEST_CASE("A hotend rack printer flushes only a hotend that held another filament", "[GCode][Rack]")
{
    // Two hotends give each filament one of its own, so a swap finds its filament already loaded. One hotend is
    // shared by both filaments and has to be flushed at every change.
    const int hotends = GENERATE(1, 2);
    CAPTURE(hotends);
    DynamicPrintConfig config = Test::multifilament_config(2, {
        { "enable_prime_tower", 0 },
        { "extruder_max_nozzle_count", std::to_string(hotends) },
        { "flush_volumes_matrix", "0,300,300,0" },
        { "flush_multiplier", "1" },
        { "change_filament_gcode", "; FLUSH {flush_length}\nM400\nT[next_filament_id]\nM400\n" },
        { "machine_start_gcode", "T[initial_no_support_extruder]\n" },
    });
    config.set_key_value("handle_hotend_as_extruder", new ConfigOptionBool(true));
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{ "extruder", 1 }}, {{ "extruder", 2 }}};
    Test::init_print({Test::cube(20), Test::cube(20)}, print, model, config, &overrides);
    std::istringstream gcode(Test::gcode(print));

    std::vector<double> flushes;
    for (std::string line; std::getline(gcode, line);)
        if (line.rfind("; FLUSH ", 0) == 0)
            flushes.push_back(std::stod(line.substr(8)));
    REQUIRE(flushes.size() > 2);
    // The first change loads an empty hotend, so it is left out in both cases.
    for (size_t i = 1; i < flushes.size(); ++i) {
        CAPTURE(i);
        if (hotends == 2)
            CHECK_THAT(flushes[i], Catch::Matchers::WithinAbs(0., 1e-6));
        else
            CHECK(flushes[i] > 1.);
    }
}

TEST_CASE("A hotend rack printer prints a layer hotend by hotend", "[GCode][Rack]")
{
    // A manual nozzle map puts filaments 0 and 2 on one hotend and 1 and 3 on the other. The flush volumes are lowest
    // between filaments of different hotends, so ordering a layer by the least flush alone goes back to a hotend it
    // already put back on the rack.
    DynamicPrintConfig config = Test::multifilament_config(4, {
        { "enable_prime_tower", 0 },
        { "extruder_max_nozzle_count", "2" },
        { "extruder_nozzle_count", "2" },
        { "extruder_nozzle_slot", "0,1" },
        { "extruder_nozzle_diameter", "0.4,0.4" },
        { "extruder_nozzle_volume_type", "Standard,Standard" },
        { "filament_map_mode", "Nozzle Manual" },
        { "filament_map", "1,1,1,1" },
        { "filament_volume_map", "0,0,0,0" },
        { "filament_nozzle_map", "0,1,0,1" },
        { "flush_volumes_matrix", "0,10,500,10, 10,0,10,500, 500,10,0,10, 10,500,10,0" },
        { "flush_multiplier", "1" },
        { "layer_change_gcode", "; LAYER\n" },
        { "change_filament_gcode", "; SWAP [next_nozzle_id] [next_filament_id]\nT[next_filament_id]\n" },
        { "machine_start_gcode", "T[initial_no_support_extruder]\n" },
    });
    config.set_key_value("handle_hotend_as_extruder", new ConfigOptionBool(true));
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{ "extruder", 1 }}, {{ "extruder", 2 }}, {{ "extruder", 3 }}, {{ "extruder", 4 }}};
    Test::init_print({Test::cube(10), Test::cube(10), Test::cube(10), Test::cube(10)}, print, model, config, &overrides);
    std::istringstream gcode(Test::gcode(print));
    const auto group = print.get_layered_nozzle_group_result();
    REQUIRE(group);
    REQUIRE(group->are_filaments_same_nozzle(0, 2));
    REQUIRE(group->are_filaments_same_nozzle(1, 3));
    REQUIRE_FALSE(group->are_filaments_same_nozzle(0, 1));

    // The hotend of each filament change, per layer.
    std::vector<std::vector<int>> layers;
    for (std::string line; std::getline(gcode, line);) {
        if (line == "; LAYER")
            layers.emplace_back();
        else if (line.rfind("; SWAP ", 0) == 0 && !layers.empty())
            layers.back().push_back(std::stoi(line.substr(7)));
    }
    REQUIRE(layers.size() > 4);
    // The first layer's order is decided before this, for adhesion.
    for (size_t layer = 1; layer < layers.size(); ++layer) {
        CAPTURE(layer, layers[layer]);
        // Each hotend is picked up once a layer: once the toolhead leaves a hotend, it doesn't come back to it.
        std::vector<int> hotends = layers[layer];
        hotends.erase(std::unique(hotends.begin(), hotends.end()), hotends.end());
        std::vector<int> distinct = hotends;
        std::sort(distinct.begin(), distinct.end());
        CHECK(std::adjacent_find(distinct.begin(), distinct.end()) == distinct.end());
    }
}

// The flush of each filament change, in order: "; FLUSH <filament> <length>" from the change G-code below.
static std::vector<std::pair<int, double>> rack_flushes(Print &print)
{
    std::istringstream gcode(Test::gcode(print));
    std::vector<std::pair<int, double>> flushes;
    for (std::string line; std::getline(gcode, line);)
        if (line.rfind("; FLUSH ", 0) == 0) {
            std::istringstream fields(line.substr(8));
            int filament = -1;
            double length = 0.;
            fields >> filament >> length;
            flushes.emplace_back(filament, length);
        }
    return flushes;
}

static constexpr const char *rack_flush_gcode = "; FLUSH [next_filament_id] {flush_length}\nM400\nT[next_filament_id]\nM400\n";

TEST_CASE("A hotend rack printer flushes from the filament the start G-code loaded", "[GCode][Rack]")
{
    // A manual nozzle map puts filaments 0 and 2 on one hotend and 1 on the other. Printed one object at a time, 0 is
    // loaded by the start G-code, so the change from 1 to 2 flushes 0 out of that hotend.
    DynamicPrintConfig config = Test::multifilament_config(3, {
        { "enable_prime_tower", 0 },
        { "print_sequence", "by object" },
        { "extruder_max_nozzle_count", "2" },
        { "extruder_nozzle_count", "2" },
        { "extruder_nozzle_slot", "0,1" },
        { "extruder_nozzle_diameter", "0.4,0.4" },
        { "extruder_nozzle_volume_type", "Standard,Standard" },
        { "filament_map_mode", "Nozzle Manual" },
        { "filament_map", "1,1,1" },
        { "filament_volume_map", "0,0,0" },
        { "filament_nozzle_map", "0,1,0" },
        { "flush_volumes_matrix", "0,500,100, 500,0,500, 100,500,0" },
        { "flush_multiplier", "1" },
        { "grab_length", "0" },
        { "change_filament_gcode", rack_flush_gcode },
        { "machine_start_gcode", "T[initial_no_support_extruder]\n" },
    });
    config.set_key_value("handle_hotend_as_extruder", new ConfigOptionBool(true));
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{{{ "extruder", 1 }}, {{ "extruder", 2 }}, {{ "extruder", 3 }}};
    Test::init_print({Test::cube(10), Test::cube(10), Test::cube(10)}, print, model, config, &overrides);
    const auto flushes = rack_flushes(print);
    REQUIRE(print.get_layered_nozzle_group_result());
    REQUIRE(print.get_layered_nozzle_group_result()->are_filaments_same_nozzle(0, 2, 0));
    REQUIRE(flushes.size() == 2);
    const double area = M_PI / 4. * 1.75 * 1.75;
    CHECK(flushes[0].first == 1);
    CHECK_THAT(flushes[0].second, Catch::Matchers::WithinAbs(0., 1e-6));
    CHECK(flushes[1].first == 2);
    CHECK_THAT(flushes[1].second, Catch::Matchers::WithinRel(100. / area, 0.001));
}

TEST_CASE("A printer with a hotend rack on one of two toolheads flushes from the filament in the incoming hotend", "[GCode][Rack][H2C]")
{
    // As on the H2C: one hotend on the left toolhead for filaments 0 and 3, and a rack on the right one, where 1 and 2
    // get a hotend each. With no prime tower the change G-code flushes. The objects print one at a time, with 1, 2,
    // 0, 1 and 3.
    DynamicPrintConfig config = Test::multifilament_config(4, {
        { "enable_prime_tower", 0 },
        { "print_sequence", "by object" },
        { "nozzle_diameter", "0.4,0.4" },
        { "extruder_max_nozzle_count", "1,6" },
        { "printer_extruder_id", "1,2" },
        { "printer_extruder_variant", "Direct Drive Standard,Direct Drive Standard" },
        { "filament_map_mode", "Manual" },
        { "filament_map", "1,2,2,1" },
        { "flush_multiplier", "1" },
        { "grab_length", "0,0" },
        { "change_filament_gcode", rack_flush_gcode },
        { "machine_start_gcode", "T[initial_no_support_extruder]\n" },
    });
    Test::size_flush_to_nozzles(config);
    Print print;
    print.set_machine(Machine::from_bambu_flag(true));
    Model model;
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> overrides{
        {{ "extruder", 2 }}, {{ "extruder", 3 }}, {{ "extruder", 1 }}, {{ "extruder", 2 }}, {{ "extruder", 4 }}};
    Test::init_print({Test::cube(10), Test::cube(10), Test::cube(10), Test::cube(10), Test::cube(10)}, print, model, config, &overrides);
    const auto flushes = rack_flushes(print);
    REQUIRE(print.topology()->has_nozzle_rack());
    REQUIRE(print.get_layered_nozzle_group_result());
    REQUIRE_FALSE(print.get_layered_nozzle_group_result()->are_filaments_same_nozzle(1, 2, 0));
    REQUIRE(flushes.size() == 4);
    const double area = M_PI / 4. * 1.75 * 1.75;
    // A swap on the rack to the empty hotend of 2.
    CHECK(flushes[0].first == 2);
    CHECK_THAT(flushes[0].second, Catch::Matchers::WithinAbs(0., 1e-6));
    // A change to the left toolhead, which holds nothing yet.
    CHECK(flushes[1].first == 0);
    CHECK_THAT(flushes[1].second, Catch::Matchers::WithinAbs(0., 1e-6));
    // Back to the right toolhead, onto the hotend that still holds 1, not the one 2 was printed with.
    CHECK(flushes[2].first == 1);
    CHECK_THAT(flushes[2].second, Catch::Matchers::WithinAbs(0., 1e-6));
    // Back to the left toolhead, whose hotend holds 0.
    CHECK(flushes[3].first == 3);
    CHECK_THAT(flushes[3].second, Catch::Matchers::WithinRel(280. / area, 0.001));
}
