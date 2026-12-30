#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include "libslic3r/Config.hpp"
#include "libslic3r/Exception.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/GCode/FiberGCodeCheck.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"

#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"
#include "test_helpers.hpp"

#include <boost/filesystem/directory.hpp>
#include <boost/filesystem/operations.hpp>
#include <boost/filesystem/path.hpp>
#include <boost/nowide/cstdlib.hpp>
#include <boost/nowide/fstream.hpp>
#include <nlohmann/json.hpp>

#include <set>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <initializer_list>
#include <string>

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

// Two filaments on a FibreSeek printer: tool 0 is the fiber head, tool 1 prints plastic. Every feature
// uses `plastic_filament`, sparse infill uses `infill_filament` (both counted from 1).
DynamicPrintConfig fibreseek_config(const std::string &plastic_filament, const std::string &infill_filament)
{
    DynamicPrintConfig config = multifilament_config(2, {
        {"gcode_flavor", "klipper"},
        {"slicing_extension", "fibreseek"},
        {"nozzle_diameter", "0.7,0.4"},
        {"filament_diameter", "1.75,1.75"},
        {"printable_area", "0x0,300x0,300x300,0x300"},
        {"printable_height", "250"},
        {"use_relative_e_distances", "1"},
        {"enable_prime_tower", "0"},
        {"skirt_loops", "0"},
        {"wall_loops", "1"},
        {"top_shell_layers", "1"},
        {"bottom_shell_layers", "1"},
        {"sparse_infill_density", "20%"},
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"sparse_infill_filament_id", infill_filament},
    });
    for (const char *key : {"outer_wall_filament_id", "inner_wall_filament_id", "internal_solid_filament_id",
                            "top_surface_filament_id", "bottom_surface_filament_id"})
        config.set_deserialize_strict(key, plastic_filament);
    size_flush_to_nozzles(config);
    return config;
}

} // namespace

TEST_CASE("Exporting a print that uses the FibreSeek fiber extruder fails", "[FibreSeek]")
{
    SECTION("for infill only") { CHECK_THROWS_AS(slice({cube(20)}, fibreseek_config("2", "1")), SlicingError); }
    SECTION("for every feature") { CHECK_THROWS_AS(slice({cube(20)}, fibreseek_config("1", "1")), SlicingError); }
}

TEST_CASE("A plastic FibreSeek print never extrudes below its layer and feeds no fiber", "[FibreSeek]")
{
    const std::string gcode = slice({cube(20)}, fibreseek_config("2", "2"));

    int         extrusions = 0;
    int         below_bed  = 0;
    int         fiber      = 0;
    GCodeReader reader;
    reader.apply_config(FullPrintConfig::defaults());
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string raw = line.raw().substr(0, line.raw().find(';'));
        if (line.cmd_is("G1") && line.extruding(self) && line.dist_XY(self) > 0) {
            ++extrusions;
            if (line.new_Z(self) < 0.2 - EPSILON)
                ++below_bed;
        }
        for (const char *token : {" U", "M1001", "M1002", "M2800", "SET_EXTRUDER_MODE"})
            if (raw.find(token) != std::string::npos)
                ++fiber;
    });
    CHECK(extrusions > 0);
    CHECK(below_bed == 0);
    CHECK(fiber == 0);
}

namespace {

DynamicPrintConfig fiber_config(int loops)
{
    DynamicPrintConfig config = fibreseek_config("2", "2");
    config.set_deserialize_strict({{"fiber_perimeters", std::to_string(loops)}, {"bottom_shell_layers", "3"}, {"top_shell_layers", "3"}});
    return config;
}

size_t count(const std::string &text, const std::string &what)
{
    size_t n = 0;
    for (size_t pos = text.find(what); pos != std::string::npos; pos = text.find(what, pos + 1))
        ++n;
    return n;
}

} // namespace

TEST_CASE("A cube with fiber perimeters passes the G-code check", "[FibreSeek]")
{
    const int         loops = GENERATE(1, 3);
    const std::string gcode = slice({make_cube(40, 40, 4)}, fiber_config(loops));

    for (const FiberViolation &violation : check_fiber_gcode(gcode))
        FAIL_CHECK("R" << violation.rule << " line " << violation.line << ": " << violation.text);
    // 20 layers without the 3 at the bottom and at the top, and the priming line.
    // The loops of a layer are one strand.
    CHECK(count(gcode, "M1001 L") == 14 + 1);
    CHECK(count(gcode, "M2800") == 14 + 1);
    CHECK(count(gcode, "\nT0 ;") == 15);
    CHECK(count(gcode, "EXTENSION|") == 0);
}

TEST_CASE("Fiber infill passes the G-code check", "[FibreSeek]")
{
    const std::string pattern = GENERATE(as<std::string>(), "lines", "grid", "spiral", "spiral_grid", "custom");
    INFO(pattern);
    DynamicPrintConfig config = fiber_config(2);
    config.set_deserialize_strict({{"fiber_infill_pattern", pattern}, {"fiber_infill_sequence", "spiral, lines 0, lines 45, spiral reversed, grid 90"}});
    Print print;
    init_and_process_print({make_cube(100, 60, 3)}, print, config);
    const PrintObject &object = *print.objects().front();
    for (size_t i = 0; i < object.layer_count(); ++i) {
        INFO("layer " << i);
        const LayerRegion &region = *object.get_layer(int(i))->regions().front();
        const bool         inside = i >= 3 && i + 3 < object.layer_count();
        CHECK((region.fiber_strands.size() + region.fiber_lines.size() > 1) == inside);
    }

    const std::string gcode = Slic3r::Test::gcode(print);
    for (const FiberViolation &violation : check_fiber_gcode(gcode))
        FAIL_CHECK("R" << violation.rule << " line " << violation.line << ": " << violation.text);
    CHECK(count(gcode, "M1001 L") == count(gcode, "M2800"));
}

TEST_CASE("Spirals fit on a small cube", "[FibreSeek]")
{
    // The spiral keeps clear of the notch that three joined loops leave.
    const std::string  pattern = GENERATE(as<std::string>(), "spiral", "spiral_grid");
    DynamicPrintConfig config  = fiber_config(3);
    config.set_deserialize_strict({{"fiber_infill_pattern", pattern}, {"wall_loops", "2"}, {"top_shell_layers", "2"}});
    INFO(pattern);
    const std::string gcode = slice({make_cube(37, 37, 2.4)}, config);
    for (const FiberViolation &violation : check_fiber_gcode(gcode))
        FAIL_CHECK("R" << violation.rule << " line " << violation.line << ": " << violation.text);
    CHECK(count(gcode, "M1001 L") > 8);
}

TEST_CASE("Fiber infill does not depend on where the part is on the plate", "[FibreSeek]")
{
    const std::string  pattern = GENERATE(as<std::string>(), "lines", "spiral_grid");
    DynamicPrintConfig config  = fiber_config(2);
    config.set_deserialize_strict({{"fiber_infill_pattern", pattern}, {"fiber_infill_direction", "17"}});
    INFO(pattern);
    // The rounding to three decimals must not make other corners than those the planner has checked.
    for (const Vec2d &offset : {Vec2d(100., 100.), Vec2d(98.12345, 103.45678), Vec2d(101.33333, 97.66666), Vec2d(120.00049, 110.00051)}) {
        INFO("at " << offset.x() << ", " << offset.y());
        Print print;
        Model model;
        init_print({make_cube(58, 49, 3)}, print, model, config);
        model.objects.front()->instances.front()->set_offset(Vec3d(offset.x(), offset.y(), 0.));
        print.apply(model, config);
        print.process();
        const std::string gcode = Slic3r::Test::gcode(print);
        CHECK(count(gcode, "M1001 L") > 5);
        CHECK(check_fiber_gcode(gcode).empty());
    }
}

TEST_CASE("An infill sequence that cannot be read is refused", "[FibreSeek]")
{
    DynamicPrintConfig config = fiber_config(1);
    config.set_deserialize_strict({{"fiber_infill_pattern", "custom"}, {"fiber_infill_sequence", "spiral, sideways"}});
    Print print;
    Model model;
    init_print({make_cube(40, 40, 4)}, print, model, config);
    CHECK(!print.validate().string.empty());
}

TEST_CASE("Fiber keeps clear of the top and bottom shells and takes the place of infill", "[FibreSeek]")
{
    Print print;
    init_and_process_print({make_cube(40, 40, 4)}, print, fiber_config(2));
    const PrintObject &object = *print.objects().front();
    REQUIRE(object.layer_count() == 20);
    for (size_t i = 0; i < object.layer_count(); ++i) {
        const LayerRegion &region = *object.get_layer(int(i))->regions().front();
        INFO("layer " << i);
        CHECK(region.fiber_strands.size() == (i >= 3 && i < 17 ? 1 : 0));
    }
}

TEST_CASE("Every copy of an object gets its fiber", "[FibreSeek]")
{
    const std::string gcode = slice({make_cube(40, 40, 3), make_cube(40, 40, 3)}, fiber_config(1));
    CHECK(check_fiber_gcode(gcode).empty());
    CHECK(count(gcode, "M1001 L") == 2 * 9 + 1);
    // Both are printed after one tool change per layer.
    CHECK(count(gcode, "\nT0 ;") == 10);
}

TEST_CASE("Slicing with fiber twice gives the same G-code", "[FibreSeek]")
{
    const auto moves = [](const std::string &gcode) {
        std::string out;
        for (size_t begin = 0; begin < gcode.size();) {
            const size_t end = std::min(gcode.find('\n', begin), gcode.size());
            if (gcode[begin] != ';')
                out.append(gcode, begin, end - begin + 1);
            begin = end + 1;
        }
        return out;
    };
    CHECK(moves(slice({make_cube(40, 40, 3)}, fiber_config(2))) == moves(slice({make_cube(40, 40, 3)}, fiber_config(2))));
}

TEST_CASE("Without fiber perimeters no fiber is laid", "[FibreSeek]")
{
    const std::string gcode = slice({make_cube(40, 40, 3)}, fiber_config(0));
    CHECK(count(gcode, "M1001") == 0);
    CHECK(count(gcode, "\nT0") == 0);
}

TEST_CASE("The preview shows fiber and its length", "[FibreSeek]")
{
    Print print;
    init_and_process_print({make_cube(40, 40, 4)}, print, fiber_config(1));
    GCodeProcessorResult result;
    const std::string    written = gcode(print, &result);

    double      fed = 0.;
    GCodeReader reader;
    reader.apply_config(FullPrintConfig::defaults());
    reader.parse_buffer(written, [&fed](GCodeReader &, const GCodeReader::GCodeLine &line) {
        float value = 0.f;
        if (line.cmd_is("G1") && line.has_value('U', value))
            fed += value;
    });
    CHECK(fed > 15 * 100.);
    CHECK(std::abs(result.fiber_length - fed) < 0.01 * fed);
    CHECK(std::count_if(result.moves.begin(), result.moves.end(), [](const GCodeProcessorResult::MoveVertex &move) {
              return move.type == EMoveType::Extrude && move.extrusion_role == erFiberPerimeter && move.width > 0.7f && move.width < 0.9f;
          }) > 15 * 10);
    CHECK(result.print_statistics.used_filaments_per_role.count(erFiberPerimeter) == 1);

    // Every move names the line of the file that makes it. A line can make several moves, for the change of speed along it.
    REQUIRE(result.lines_ends.size() == size_t(std::count(written.begin(), written.end(), '\n')));
    size_t extrusions = 0;
    size_t wrong      = 0;
    for (size_t i = 0; i + 1 < result.moves.size(); ++i) {
        const GCodeProcessorResult::MoveVertex &move = result.moves[i];
        if (move.type != EMoveType::Extrude || move.extrusion_role == erCustom || result.moves[i + 1].gcode_id == move.gcode_id)
            continue;
        REQUIRE(move.gcode_id > 1);
        REQUIRE(move.gcode_id <= result.lines_ends.size());
        const size_t      begin = result.lines_ends[move.gcode_id - 2];
        const std::string line  = written.substr(begin, result.lines_ends[move.gcode_id - 1] - begin);
        const size_t      x     = line.find(" X");
        ++extrusions;
        if (line.compare(0, 2, "G1") != 0 || (x != std::string::npos && std::abs(std::stod(line.substr(x + 2)) - move.position.x()) > 0.002))
            ++wrong;
    }
    CHECK(extrusions > 100);
    CHECK(wrong == 0);
}

TEST_CASE("Fiber perimeters are refused where they cannot be printed", "[FibreSeek]")
{
    const auto error = [](DynamicPrintConfig config, std::initializer_list<ConfigBase::SetDeserializeItem> changes) {
        config.set_deserialize_strict(changes);
        Print print;
        Model model;
        init_print({cube(20), cube(20)}, print, model, config);
        return print.validate().opt_key;
    };
    CHECK(error(fiber_config(1), {}).empty());
    CHECK(error(fiber_config(1), {{"slicing_extension", ""}}) == "fiber_perimeters");
    CHECK(error(fiber_config(1), {{"print_sequence", "by object"}}) == "fiber_perimeters");
}

TEST_CASE("Files of the vendor's slicer show their fiber and its length", "[FibreSeek]")
{
    const char *directory = boost::nowide::getenv("ORCA_FIBRESEEK_VENDOR_GCODE");
    if (directory == nullptr || !boost::filesystem::is_directory(directory))
        SKIP("ORCA_FIBRESEEK_VENDOR_GCODE does not name a directory of vendor files");

    int checked = 0;
    for (const auto &entry : boost::filesystem::recursive_directory_iterator(directory)) {
        if (entry.path().extension() != ".gcode")
            continue;
        const std::string       data_tag = "; MATERIAL_PRINT_DATA: ";
        boost::nowide::ifstream file(entry.path().string());
        std::string             line;
        int                     strands = 0;
        double                  vendor_length = 0.;
        while (std::getline(file, line))
            if (line.rfind("M1001", 0) == 0)
                ++strands;
            else if (line.rfind(data_tag, 0) == 0)
                for (const nlohmann::json &tool : nlohmann::json::parse(line.substr(data_tag.size())))
                    for (const nlohmann::json &material : tool["Materials"])
                        if (material["MaterialType"] == 1)
                            vendor_length = 1000. * material["Length"].get<double>();
        if (strands == 0)
            continue;

        INFO(entry.path().filename().string());
        GCodeProcessor processor;
        processor.process_file(entry.path().string());
        const GCodeProcessorResult &result = processor.get_result();
        // The vendor leaves out the 55 mm that bring the fiber back to the nozzle after each cut.
        const double length = result.fiber_length - 55. * strands;
        CHECK(std::abs(length - vendor_length) < 0.01 * vendor_length);
        CHECK(std::any_of(result.moves.begin(), result.moves.end(), [](const GCodeProcessorResult::MoveVertex &move) {
            return move.type == EMoveType::Extrude && move.extrusion_role == erFiberPerimeter;
        }));
        ++checked;
    }
    CHECK(checked > 0);
}

TEST_CASE("The end of the file describes the print, and the file opens with all of its layers", "[FibreSeek]")
{
    const std::string gcode = slice({make_cube(40, 40, 4)}, fiber_config(2));
    CHECK(gcode.find("\n; PRINTING_MODE: Plastic and Composite\n") != std::string::npos);

    const std::string tag = "\n; PRINTINFO: ";
    REQUIRE(count(gcode, tag) == 1);
    const size_t         begin = gcode.find(tag) + tag.size();
    const nlohmann::json info  = nlohmann::json::parse(gcode.substr(begin, gcode.find('\n', begin) - begin));
    const nlohmann::json model = info["model_info"];
    CHECK(model["total_layers"] == 20);
    CHECK(model["total_height"] == 4.);
    for (const char *axis : {"X", "Y"})
        CHECK(std::abs(model["boundingbox_max"][axis].get<double>() - model["boundingbox_min"][axis].get<double>() - 40.) < 0.1);
    CHECK(info["time"] > 60);
    CHECK(info["extruders"]["0"]["f"]["length"] > 1.);
    CHECK(info["extruders"]["0"]["p"]["length"] > 0.);
    CHECK(info["extruders"]["1"]["p"]["length"] > 0.);

    const boost::filesystem::path path = boost::filesystem::temp_directory_path() / boost::filesystem::unique_path("fibreseek-%%%%%%.gcode");
    {
        boost::nowide::ofstream file(path.string());
        file << gcode;
    }
    GCodeProcessor processor;
    processor.process_file(path.string());
    boost::filesystem::remove(path);
    std::set<unsigned int> layers;
    for (const GCodeProcessorResult::MoveVertex &move : processor.get_result().moves)
        if (move.type == EMoveType::Extrude)
            layers.insert(move.layer_id);
    CHECK(layers.size() == 20);
}

TEST_CASE("G-code whose fiber fails the check is not exported", "[FibreSeek]")
{
    // The end of the fiber would not reach the nozzle.
    DynamicPrintConfig config = fiber_config(1);
    config.set_deserialize_strict({{"fibreseek_restart_feed", "50"}});
    CHECK_THROWS_AS(slice({make_cube(40, 40, 3)}, config), SlicingError);
}
