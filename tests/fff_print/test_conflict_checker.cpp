#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/GCode/ConflictChecker.hpp"
#include "libslic3r/GCode/GCodeProcessor.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

#include <utility>
#include <vector>

#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;
using Catch::Matchers::WithinAbs;

namespace {

// Two 10 mm cubes printed as separate objects, the second shifted along X by `offset`, at the
// positions given (not arranged apart).
ConflictResultOpt conflict_between_cubes(double offset)
{
    TriangleMesh first  = make_cube(10., 10., 10.);
    TriangleMesh second = make_cube(10., 10., 10.);
    first.translate(50.f, 50.f, 0.f);
    second.translate(float(50. + offset), 50.f, 0.f);

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "layer_height", "0.2" }, { "initial_layer_print_height", "0.2" } });

    Print print;
    Model model;
    init_print({ std::move(first), std::move(second) }, print, model, config, nullptr, false);
    print.process();
    return print.get_conflict_result();
}

} // namespace

TEST_CASE("Objects whose extrusions cross are reported as a path conflict", "[ConflictChecker]")
{
    // A 5 mm shift puts half of each cube inside the other, so their walls cross on every layer of the
    // 10 mm high cubes.
    const ConflictResultOpt conflict = conflict_between_cubes(5.);
    REQUIRE(conflict.has_value());
    CHECK(conflict->_obj1 != conflict->_obj2);
    CHECK(conflict->_height <= 10.);
}

TEST_CASE("Objects apart from each other have no path conflict", "[ConflictChecker]")
{
    // 30 mm between the cube origins leaves a 20 mm gap between the 10 mm cubes.
    CHECK_FALSE(conflict_between_cubes(30.).has_value());
}

TEST_CASE("Copies of an object printed over each other are reported as a path conflict", "[ConflictChecker]")
{
    // Two instances of one 10 mm cube: not arranged, both stay at the origin of the object; arranged, they are
    // placed apart.
    const bool arranged = GENERATE(false, true);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "layer_height", "0.2" }, { "initial_layer_print_height", "0.2" } });

    TriangleMesh cube = make_cube(10., 10., 10.);
    cube.translate(50.f, 50.f, 0.f);
    Print print;
    Model model;
    std::vector<TriangleMesh> meshes;
    meshes.emplace_back(std::move(cube));
    init_print(std::move(meshes), print, model, config, nullptr, arranged, 2);
    print.process();
    CHECK(print.get_conflict_result().has_value() == ! arranged);
}

TEST_CASE("Supports that the export joins or cuts where they overlap on the bed are no path conflict",
    "[ConflictChecker][TreeSupport][Organic][Regression]")
{
    // The export prints the first layers of two Organic supports as one, or cuts an Organic one by the other support,
    // while the check reads them as each object made them, with lines of both on each other. Two supports of other
    // styles, one of them printed after a whole Organic one, and a support in the wall of the other object do print
    // over each other.
    enum class Beside { Plate, Copy, Wall };
    struct Case
    {
        SupportMaterialStyle first;
        SupportMaterialStyle second;
        const char          *sequence;
        Beside               beside;
        bool                 conflict;
    };
    const Case c = GENERATE(Case{ smsTreeOrganic, smsTreeOrganic, "by layer", Beside::Plate, false },
        Case{ smsTreeOrganic, smsTreeOrganic, "by layer", Beside::Copy, false },
        Case{ smsTreeOrganic, smsTreeOrganic, "by object", Beside::Plate, false },
        Case{ smsTreeOrganic, smsGrid, "by layer", Beside::Plate, false },
        Case{ smsGrid, smsTreeOrganic, "by layer", Beside::Plate, false },
        Case{ smsTreeOrganic, smsGrid, "by object", Beside::Plate, true },
        Case{ smsTreeOrganic, smsTreeOrganic, "by layer", Beside::Wall, true },
        Case{ smsGrid, smsGrid, "by layer", Beside::Plate, true });
    CAPTURE(int(c.first), int(c.second), c.sequence, int(c.beside));
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "layer_height", .2 }, { "initial_layer_print_height", .2 },
        { "enable_support", 1 }, { "support_threshold_angle", 30 }, { "support_angle", 90. }, { "raft_layers", 0 },
        { "raft_first_layer_expansion", 3. }, { "raft_first_layer_density", "90%" },
        { "initial_layer_line_width", .5 }, { "brim_type", "no_brim" }, { "skirt_loops", 0 },
        { "print_sequence", c.sequence } });
    const auto set_style = [](auto &settings, const SupportMaterialStyle style) {
        settings.set_key_value("support_type",
            new ConfigOptionEnum<SupportType>(style == smsGrid ? stNormalAuto : stTreeAuto));
        settings.set_key_value("support_style", new ConfigOptionEnum<SupportMaterialStyle>(style));
    };
    set_style(config, c.first);
    // A plate on a column, and another object beside it, 2 mm from the plate. The lines on the bed run along X.
    TriangleMesh plate = make_cube(16., 16., 1.), column = make_cube(4., 4., 4.);
    plate.translate(80.f, 80.f, 3.f);
    column.translate(86.f, 86.f, 0.f);
    plate.merge(column);
    std::vector<TriangleMesh> meshes{ plate };
    if (c.beside == Beside::Plate) {
        meshes.push_back(plate);
        meshes.back().translate(18.f, 0.f, 0.f);
    } else if (c.beside == Beside::Wall) {
        meshes.push_back(make_cube(4., 16., 4.));
        meshes.back().translate(98.f, 80.f, 0.f);
    }
    Print print;
    Model model;
    init_print(std::move(meshes), print, model, config, nullptr, false);
    if (c.beside == Beside::Copy) {
        ModelInstance &copy = *model.objects.front()->add_instance(*model.objects.front()->instances.front());
        copy.set_offset(copy.get_offset() + Vec3d(18., 0., 0.));
        print.apply(model, config);
    }
    if (c.second != c.first) {
        set_style(model.objects.back()->config, c.second);
        print.apply(model, config);
    }
    print.process();
    // What the two print on the bed as made overlaps.
    std::vector<Polygons> on_bed;
    for (const PrintObject *object : print.objects())
        for (const PrintInstance &instance : object->instances()) {
            Polygons covered = object->support_layers().empty() ? to_polygons(object->layers().front()->lslices) :
                object->support_layers().front()->support_fills.polygons_covered_by_spacing();
            for (Polygon &polygon : covered)
                polygon.translate(instance.shift);
            on_bed.push_back(union_(covered));
        }
    REQUIRE(on_bed.size() == 2);
    REQUIRE(area(intersection(on_bed[0], on_bed[1])) > scaled<double>(2.) * scaled<double>(1.));
    const ConflictResultOpt conflict = print.get_conflict_result();
    CHECK(conflict.has_value() == c.conflict);
    if (c.conflict) {
        REQUIRE(conflict.has_value());
        CHECK_THAT(conflict->_height, WithinAbs(0., EPSILON));
    } else if (c.beside == Beside::Plate) {
        // A line of both supports on the next layer, at one place, is reported there.
        PrintObjectPtrs objects;
        for (PrintObject *object : print.objects()) {
            objects.push_back(object);
            Polyline line(Point::new_scale(95., 100.), Point::new_scale(99., 100.));
            line.translate(-object->instances().front().shift);
            REQUIRE(object->support_layers().size() > 1);
            object->support_layers()[1]->support_fills.append(
                ExtrusionPath(Polyline3(line), ExtrusionPath(erSupportMaterial, .1, .5f, .2f)));
        }
        const ConflictResultOpt above = ConflictChecker::find_inter_of_lines_in_diff_objs(objects, {});
        REQUIRE(above.has_value());
        CHECK_THAT(above->_height, WithinAbs(.2, EPSILON));
    }
}

TEST_CASE("Overlapping objects are reported at their lowest conflicting layer", "[ConflictChecker]")
{
    // Two 20mm cubes that overlap by 10mm cross each other's walls on every layer. The layers are checked in parallel,
    // and the lowest of them is reported, whichever thread finds a conflict first.
    Print print;
    Model model;
    place_two_cubes_apart(-10., {{"layer_height", 0.2}}, print, model);
    print.process();

    const ConflictResultOpt conflict = print.get_conflict_result();
    REQUIRE(conflict.has_value());
    CHECK_THAT(conflict->_height, WithinAbs(print.objects().front()->layers().front()->bottom_z(), EPSILON));
}
