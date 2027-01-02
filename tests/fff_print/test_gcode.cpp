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
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Preset.hpp"
#include "libslic3r/PresetBundle.hpp"

#include "test_helpers.hpp"
#include "test_utils.hpp"

#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/libslic3r.h"
#include <algorithm>
#include <cctype>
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
#include <optional>
#include <sstream>
#include <string>
#include <string_view>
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
    print.is_BBL_printer() = bbl;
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
