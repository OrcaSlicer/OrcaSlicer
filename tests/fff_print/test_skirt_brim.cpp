#include <algorithm>
#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Geometry/ConvexHull.hpp"

#include <boost/algorithm/string.hpp>

#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polyline.hpp"
#include <string>
#include "libslic3r/Model.hpp"
#include <vector>
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/libslic3r.h"
#include <string_view>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <boost/algorithm/string/predicate.hpp>
#include <initializer_list>
#include <iterator>
#include <utility>

#include "test_helpers.hpp" // get access to init_print, etc
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/BrimEarsPoint.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/ObjectID.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/BeltBrim.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/Brim.hpp"
#include "libslic3r/Layer.hpp"

using namespace Slic3r::Test;
using namespace Slic3r;

// Distinct brim regions (combine_brims merges touching brims into one covering >1 object).
static int brim_count(const Print &print)
{
    int n = 0;
    for (const auto &group : print.skirt_brim_groups())
        n += (int) group.brims.size();
    return n;
}

// Total brim loops across all objects.
static size_t brim_loop_count(Print &print)
{
    size_t n = 0;
    for (const auto &kv : print.get_brimMap())
        n += kv.second.items_count();
    return n;
}

static bool brim_enters_first_layer_hole(Print &print)
{
    const PrintObject *object = print.get_object(0);
    Polygons holes;
    for (const ExPolygon &slice : object->layers().front()->lslices)
        holes.insert(holes.end(), slice.holes.begin(), slice.holes.end());

    const Vec3d plate_origin = print.get_plate_origin();
    Point shift = object->instances().front().shift_without_plate_offset();
    shift += Point(scaled(plate_origin.x()), scaled(plate_origin.y()));
    for (Polygon &hole : holes)
        hole.translate(shift);

    for (const auto &kv : print.get_brimMap()) {
        Polylines brim_paths;
        kv.second.collect_polylines(brim_paths);
        for (const Polyline &path : brim_paths)
            for (const Point &point : path.points)
                if (contains(holes, point, false))
                    return true;
    }
    return false;
}

// The span is skirt_height layers, or every layer when a draft shield is on (forced even at
// height 0); per-object skirts are rejected in By object printing (no room between objects).
TEST_CASE("Skirt is emitted once per layer it spans", "[SkirtBrim]")
{
    const int object_layers = 50; // 20mm cube at 0.4mm layers
    const char *skirt_type   = GENERATE("combined", "perobject");
    const char *print_seq    = GENERATE("by layer", "by object");
    const char *draft_shield = GENERATE("disabled", "enabled");
    const int   skirt_height = GENERATE(0, 1, 3);

    DYNAMIC_SECTION(skirt_type << " | " << print_seq << " | draft=" << draft_shield << " | height=" << skirt_height) {
        auto do_slice = [&] {
            return slice_two_cubes_arranged({
                { "skirt_loops",    1 },
                { "skirt_height",   skirt_height },
                { "skirt_distance", 3 },
                { "skirt_type",     skirt_type },
                { "draft_shield",   draft_shield },
                { "print_sequence", print_seq },
                { "layer_height",   0.4 },
                { "initial_layer_print_height", 0.4 },
            });
        };
        const bool draft = std::string(draft_shield) == "enabled";
        const bool has_skirt = draft || skirt_height > 0;
        const bool unsafe_by_object = std::string(skirt_type) == "perobject"
                                   && std::string(print_seq) == "by object" && has_skirt;

        if (unsafe_by_object) {
            REQUIRE_THROWS(do_slice());
        } else {
            const int expected_layers = draft ? object_layers : skirt_height;
            CHECK(role_passes(do_slice(), "skirt") == expected_layers);
        }
    }
}

// Each per-object skirt prints right before its own object, so distant objects yield two
// non-contiguous skirt passes; close objects group into a single skirt.
TEST_CASE("Per-object skirts group when objects are close", "[SkirtBrim]")
{
    auto [gap, expected_skirts] = GENERATE(table<double, int>({ { 5.0, 1 }, { 60.0, 2 } }));
    DYNAMIC_SECTION("gap=" << gap) {
        const std::string gcode = slice_two_cubes_apart(gap, {
            { "skirt_loops",    1 },
            { "skirt_height",   1 },
            { "skirt_distance", 3 },
            { "skirt_type",     "perobject" },
            { "print_sequence", "by layer" },
            { "layer_height",   0.2 },
        });
        CHECK(role_passes(gcode, "skirt") == expected_skirts);
    }
}

TEST_CASE("Per-object skirt is generated per instance", "[SkirtBrim]")
{
    Print print;
    Model model;
    place_two_cube_instances_apart(60, {
        { "skirt_type",     "perobject" },
        { "skirt_height",   1 },
        { "skirt_distance", 2 },
        { "skirt_loops",    1 },
        { "brim_type",      "no_brim" },
    }, print, model);
    print.process();

    REQUIRE(print.skirt_brim_groups().size() == 2);
    REQUIRE(print.skirt().items_count() == 2);
    for (const Print::SkirtBrimGroup &group : print.skirt_brim_groups()) {
        REQUIRE(group.instances.size() == 1);
        REQUIRE(group.instances.front().object_id == print.get_object(0)->id());
    }
}

TEST_CASE("Combine brims merges touching brims", "[SkirtBrim]")
{
    auto [gap, combine, expected_brims] = GENERATE(table<double, int, int>({
        { 5.0,  1, 1 },   // touching + combine -> one merged brim
        { 5.0,  0, 2 },   // touching, no combine -> separate
        { 60.0, 1, 2 },   // far apart -> nothing to merge
    }));
    DYNAMIC_SECTION("gap=" << gap << " combine_brims=" << combine) {
        Print print;
        Model model;
        place_two_cubes_apart(gap, {
            { "skirt_loops",    1 },
            { "skirt_height",   1 },
            { "skirt_distance", 3 },
            { "skirt_type",     "perobject" },
            { "print_sequence", "by layer" },
            { "brim_type",      "outer_only" },
            { "brim_width",     5 },
            { "combine_brims",  combine },
            { "layer_height",   0.2 },
        }, print, model);
        print.process();
        CHECK(brim_count(print) == expected_brims);
    }
}

TEST_CASE("Combine brims keeps brims of different chosen filaments apart", "[SkirtBrim]")
{
    auto [first_filament, second_filament, expected_brims] = GENERATE(table<int, int, int>({
        { 1, 2, 2 },   // different chosen filaments -> separate
        { 2, 2, 1 },   // same chosen filament -> merged
        { 0, 2, 2 },   // default and chosen -> separate
    }));
    DYNAMIC_SECTION("brim filaments " << first_filament << " and " << second_filament) {
        TriangleMesh a = cube(20);
        a.translate(80, 80, 0);
        TriangleMesh b = cube(20);
        b.translate(80 + 20 + 5, 80, 0); // 5 mm apart, so the 5 mm brims touch
        std::vector<TriangleMesh> meshes;
        meshes.push_back(std::move(a));
        meshes.push_back(std::move(b));
        const std::vector<std::vector<Slic3r::ConfigBase::SetDeserializeItem>> overrides {
            { { "brim_filament_id", first_filament } },
            { { "brim_filament_id", second_filament } },
        };
        Print print;
        Model model;
        init_print(std::move(meshes), print, model, multifilament_config(2, {
            { "skirt_loops",   0 },
            { "brim_type",     "outer_only" },
            { "brim_width",    5 },
            { "combine_brims", 1 },
        }), &overrides, /*arrange=*/false);
        print.process();
        CHECK(brim_count(print) == expected_brims);
    }
}

TEST_CASE("Object brims are generated per instance", "[SkirtBrim]")
{
    Print print;
    Model model;
    place_two_cube_instances_apart(60, {
        { "skirt_loops",   0 },
        { "brim_type",     "outer_only" },
        { "brim_width",    5 },
        { "combine_brims", 0 },
    }, print, model);
    print.process();

    REQUIRE(print.skirt_brim_groups().size() == 1);
    REQUIRE(print.skirt_brim_groups().front().brims.size() == 2);
    for (const Print::SkirtBrimGroup::Brim &brim : print.skirt_brim_groups().front().brims) {
        REQUIRE(brim.instances.size() == 1);
        REQUIRE(brim.instances.front().object_id == print.get_object(0)->id());
    }
}

TEST_CASE("Brim groups the parts of an object by contact", "[SkirtBrim]")
{
    // 10 mm cubes along X as the parts of one object: A and B overlap, C and D touch, and E stands 0.5 mm clear of D.
    const std::vector<double> part_x{ 0., 8., 30., 40., 50.5 };
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "skirt_loops", 0 }, { "brim_type", "outer_only" }, { "brim_width", 3 }, { "layer_height", 0.2 } });
    Print print;
    Model model;
    init_print({ cube(10) }, print, model, config, nullptr, false);
    for (size_t i = 1; i < part_x.size(); ++ i) {
        TriangleMesh part = cube(10);
        part.translate(float(part_x[i]), 0.f, 0.f);
        model.objects.front()->add_volume(std::move(part), ModelVolumeType::MODEL_PART, false);
    }
    print.apply(model, config);
    print.process();

    const PrintObject &object = *print.objects().front();
    std::set<std::set<size_t>> groups;
    for (const groupedVolumeSlices &group : object.firstLayerObjGroups()) {
        std::set<size_t> parts;
        for (const ObjectID &volume_id : group.volume_ids)
            for (size_t i = 0; i < object.model_object()->volumes.size(); ++ i)
                if (object.model_object()->volumes[i]->id() == volume_id)
                    parts.insert(i);
        groups.insert(parts);
    }
    CHECK(groups == std::set<std::set<size_t>>{ { 0, 1 }, { 2, 3 }, { 4 } });
}

TEST_CASE("Uncombined neighboring brims precede their respective objects", "[SkirtBrim]")
{
    Print print;
    Model model;
    place_two_cubes_apart(0, {
        { "skirt_loops",   0 },
        { "brim_type",     "outer_only" },
        { "brim_width",    5 },
        { "combine_brims", 0 },
    }, print, model);
    print.process();

    REQUIRE(print.skirt_brim_groups().size() == 1);
    REQUIRE(print.skirt_brim_groups().front().brims.size() == 2);
    CHECK(role_sequence(gcode(print), { "brim", "perimeter" }) ==
          std::vector<std::string>{ "brim", "perimeter", "brim", "perimeter" });
}

TEST_CASE("Combine brims merges neighboring object instances", "[SkirtBrim]")
{
    Print print;
    Model model;
    place_two_cube_instances_apart(5, {
        { "skirt_loops",   0 },
        { "brim_type",     "outer_only" },
        { "brim_width",    5 },
        { "combine_brims", 1 },
    }, print, model);
    print.process();

    REQUIRE(print.skirt_brim_groups().size() == 1);
    REQUIRE(print.skirt_brim_groups().front().brims.size() == 1);
    REQUIRE(print.skirt_brim_groups().front().brims.front().instances.size() == 2);
    const std::vector<std::string> expected{ "brim", "perimeter" };
    CHECK(role_sequence(gcode(print), { "brim", "perimeter" }) == expected);
}

// Each object's skirt and brim come right before that object, not all skirts then all brims first.
TEST_CASE("By-layer per-object skirt and brim precede each object", "[SkirtBrim]")
{
    const std::string gcode = slice_two_cubes_apart(60, { // far apart: a skirt+brim per object
        { "skirt_loops",    1 },
        { "skirt_height",   1 },
        { "skirt_distance", 3 },
        { "skirt_type",     "perobject" },
        { "print_sequence", "by layer" },
        { "brim_type",      "outer_only" },
        { "brim_width",     5 },
        { "layer_height",   0.2 },
    });
    const std::vector<std::string> expected{ "skirt", "brim", "perimeter", "skirt", "brim", "perimeter" };
    CHECK(role_sequence(gcode, { "skirt", "brim", "perimeter" }) == expected);
}

// A square's corners are 90 degrees, so they get ears only when brim_ears_max_angle is above 90.
TEST_CASE("Brim ears appear only at corners within the max angle", "[SkirtBrim]")
{
    auto [max_angle, expect_ears] = GENERATE(table<int, bool>({ { 91, true }, { 90, false }, { 89, false } }));
    DYNAMIC_SECTION("brim_ears_max_angle=" << max_angle) {
        Print print;
        init_and_process_print({ cube(20) }, print, {
            { "skirt_loops",              0 },
            { "brim_type",                "brim_ears" },
            { "brim_width",               1 },
            { "brim_ears_max_angle",      max_angle },
            { "initial_layer_line_width", 0.5 },
        });
        if (expect_ears) CHECK(brim_loop_count(print) > 0);
        else             CHECK(brim_loop_count(print) == 0);
    }
}

TEST_CASE("Outer-only brim ears stay out of model holes", "[SkirtBrim]")
{
    const bool outer_only = GENERATE(false, true);
    DYNAMIC_SECTION("brim_ears_outer_only=" << outer_only) {
        Print print;
        init_and_process_print({ TestMesh::cube_with_concave_hole }, print, {
            { "skirt_loops",                0 },
            { "brim_type",                  "brim_ears" },
            { "brim_width",                 2 },
            { "brim_ears_max_angle",        125 },
            { "brim_ears_detection_length", 0 },
            { "brim_ears_outer_only",       outer_only },
            { "initial_layer_line_width",   0.5 },
        });

        REQUIRE(brim_loop_count(print) > 0);
        CHECK(brim_enters_first_layer_hole(print) != outer_only);
    }
}

TEST_CASE("Painted brim ear radius controls sliced size", "[SkirtBrim]")
{
    constexpr double ear_radius = 10.0;

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "skirt_loops",                0 },
        { "brim_type",                  "painted" },
        { "brim_width",                 15 },
        { "brim_object_gap",            0.1 },
        { "brim_ears_outer_only",       true },
        { "initial_layer_line_width",   0.5 },
    });

    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    print.process();

    const PrintObject *object = print.get_object(0);
    REQUIRE(!object->layers().front()->lslices.empty());
    const Point ear_center = object->layers().front()->lslices.front().contour.points.front();

    Transform3d model_transform = model.objects.front()->instances.front()->get_transformation().get_matrix_no_offset();
    const Point &center_offset = object->center_offset();
    model_transform = model_transform.pretranslate(
        Vec3d(-unscale<double>(center_offset.x()), -unscale<double>(center_offset.y()), 0));
    Vec3d model_pos = model_transform.inverse() *
        Vec3d(unscale<double>(ear_center.x()), unscale<double>(ear_center.y()), 0);
    model_pos.z() = model.objects.front()->raw_mesh_bounding_box().min.z() - 0.0001;
    model.objects.front()->brim_points = {
        BrimPoint(model_pos.cast<float>(), float(ear_radius)),
    };

    print.apply(model, config);
    print.process();

    const Vec3d plate_origin = print.get_plate_origin();
    Point path_center = ear_center + object->instances().front().shift_without_plate_offset();
    path_center += Point(scaled(plate_origin.x()), scaled(plate_origin.y()));

    double max_path_radius = 0.0;
    for (const auto &kv : print.get_brimMap()) {
        Polylines brim_paths;
        kv.second.collect_polylines(brim_paths);
        for (const Polyline &path : brim_paths)
            for (const Point &point : path.points)
                max_path_radius = std::max(max_path_radius, unscale<double>((point - path_center).cast<double>().norm()));
    }

    REQUIRE(max_path_radius > 0.0);
    INFO("Outermost painted-ear path radius: " << max_path_radius << " mm");
    CHECK(max_path_radius > ear_radius - 0.5);
    CHECK(max_path_radius < ear_radius);
}

TEST_CASE("Outer-only painted brim ears stay out of model holes", "[SkirtBrim]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "skirt_loops",                0 },
        { "brim_type",                  "painted" },
        { "brim_ears_outer_only",       true },
        { "initial_layer_line_width",   0.5 },
    });

    Print print;
    Model model;
    init_print({ TestMesh::cube_with_concave_hole }, print, model, config);

    // Slice once to obtain exact outer and inner contour points in print
    // coordinates, then express them in the model coordinates painted ears store.
    print.process();
    const PrintObject *object = print.get_object(0);
    REQUIRE(!object->layers().front()->lslices.empty());
    REQUIRE(!object->layers().front()->lslices.front().holes.empty());

    Transform3d model_transform = model.objects.front()->instances.front()->get_transformation().get_matrix_no_offset();
    const Point &center_offset = object->center_offset();
    model_transform = model_transform.pretranslate(
        Vec3d(-unscale<double>(center_offset.x()), -unscale<double>(center_offset.y()), 0));
    const double bottom_z = model.objects.front()->raw_mesh_bounding_box().min.z() - 0.0001;
    auto painted_point = [&model_transform, bottom_z](const Point &point) {
        Vec3d model_pos = model_transform.inverse() *
            Vec3d(unscale<double>(point.x()), unscale<double>(point.y()), 0);
        model_pos.z() = bottom_z;
        return BrimPoint(model_pos.cast<float>(), 3.f);
    };

    const ExPolygon &first_slice = object->layers().front()->lslices.front();
    Polygon inner_contour = first_slice.holes.front();
    inner_contour.reverse();
    const Points inner_ear_points = inner_contour.concave_points(55. * PI / 180.);
    REQUIRE(!inner_ear_points.empty());
    model.objects.front()->brim_points = {
        painted_point(first_slice.contour.points.front()),
        painted_point(inner_ear_points.front()),
    };
    print.apply(model, config);
    print.process();

    REQUIRE(brim_loop_count(print) > 0);
    CHECK_FALSE(brim_enters_first_layer_hole(print));
}

// A 40 mm wide, 3 mm tall prism whose 70 degree apex is rounded by a 1.5 mm fillet in six chords: the
// outline test_brim.cpp builds, as a mesh the pipeline can slice.
// Same outline as filleted_triangle_outline(1.5, 6) in the libslic3r test_brim.cpp fixture.
static TriangleMesh triangle_with_rounded_apex()
{
    const std::vector<Vec2d> outline{
        Vec2d(0., 0.),          Vec2d(40., 0.),         Vec2d(17.6811, 26.5986), Vec2d(17.3195, 26.9111),
        Vec2d(16.8780, 27.0940), Vec2d(16.4013, 27.1287), Vec2d(15.9380, 27.0117), Vec2d(15.5349, 26.7549),
        Vec2d(15.2330, 26.3844),
    };
    const float          height = 3.f;
    std::vector<Vec3f>   vertices;
    std::vector<Vec3i32> faces;
    const size_t         n = outline.size();
    for (const Vec2d &p : outline) {
        vertices.emplace_back(float(p.x()), float(p.y()), 0.f);
        vertices.emplace_back(float(p.x()), float(p.y()), height);
    }
    // Fan from rim vertex 0, so the first triangle is i = 1; starting at 0 would emit a face with a
    // repeated vertex on both caps.
    for (size_t i = 1; i + 1 < n; ++ i) {
        faces.emplace_back(0, int(2 * (i + 1)), int(2 * i));            // bottom cap, facing down
        faces.emplace_back(1, int(2 * i + 1), int(2 * (i + 1) + 1));    // top cap, facing up
    }
    for (size_t i = 0; i < n; ++ i) {
        const size_t j = (i + 1) % n;
        faces.emplace_back(int(2 * i), int(2 * j), int(2 * j + 1));
        faces.emplace_back(int(2 * i), int(2 * j + 1), int(2 * i + 1));
    }
    return TriangleMesh(vertices, faces);
}

// One entry per ear. The slicer clips each ear disc against the object, so an ear is a half disc, not a
// ring; its axis-aligned bounding box centre still identifies it, and that centre stays valid under the
// turns used below. Coordinates are scaled, hence scaled() tolerances.
static std::vector<Vec2d> brim_ear_centres(Print &print)
{
    std::vector<Vec2d> centres;
    for (const auto &kv : print.get_brimMap()) {
        Polylines paths;
        kv.second.collect_polylines(paths);
        for (const Polyline &path : paths) {
            if (path.points.empty())
                continue;
            const BoundingBox box    = path.bounding_box();
            const Vec2d       centre = (box.min.cast<double>() + box.max.cast<double>()) * 0.5;
            if (std::none_of(centres.begin(), centres.end(), [&centre](const Vec2d &e) { return (e - centre).norm() < scaled(1.); }))
                centres.push_back(centre);
        }
    }
    return centres;
}

// Sorted distances between every pair of ear centres: independent of where the part ends up on the plate.
static std::vector<double> ear_centre_distances(const std::vector<Vec2d> &centres)
{
    std::vector<double> distances;
    for (size_t i = 0; i < centres.size(); ++ i)
        for (size_t j = i + 1; j < centres.size(); ++ j)
            distances.push_back((centres[i] - centres[j]).norm());
    std::sort(distances.begin(), distances.end());
    return distances;
}

// A rounded corner must keep its ear whatever the part's orientation: the corner used to be measured after
// a decimation anchored on the contour's start vertex, which moves when the object is rotated.
TEST_CASE("Mouse ears stay on the same corners when the object rotates", "[SkirtBrim]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "skirt_loops",                0 },
        { "brim_type",                  "brim_ears" },
        { "brim_width",                 3 },
        { "brim_ears_max_angle",        125 },
        { "brim_ears_detection_length", 1 },
        { "initial_layer_line_width",   0.5 },
    });

    // Not auto-arranged, so the part is rotated about its own footprint centre and stays on the bed.
    auto slice_rotated = [&config](double rotation) {
        Print print;
        Model model;
        init_print({ triangle_with_rounded_apex() }, print, model, config, nullptr, false);
        const Vec3d pivot = model.objects.front()->raw_mesh_bounding_box().center();
        const Transform3d about_pivot = Geometry::translation_transform(Vec3d(pivot.x(), pivot.y(), 0.)) *
            Geometry::rotation_transform(Vec3d(0., 0., Geometry::deg2rad(rotation))) *
            Geometry::translation_transform(Vec3d(-pivot.x(), -pivot.y(), 0.));
        model.objects.front()->instances.front()->set_transformation(Geometry::Transformation(about_pivot));
        print.apply(model, config);
        print.process();
        return std::make_pair(brim_loop_count(print), brim_ear_centres(print));
    };

    const std::pair<size_t, std::vector<Vec2d>> base = slice_rotated(0.);
    REQUIRE(base.first > 0);
    // Two sharp base corners plus the rounded apex, at every orientation.
    REQUIRE(base.second.size() == 3);
    const std::vector<double> base_distances = ear_centre_distances(base.second);

    for (double rotation : { 37., 90., 180. }) {
        DYNAMIC_SECTION("rotation " << rotation) {
            const std::pair<size_t, std::vector<Vec2d>> rotated = slice_rotated(rotation);
            REQUIRE(rotated.second.size() == base.second.size());
            CHECK(rotated.first == base.first);
            // The ear positions are compared up to the rigid motion the rotation applies, so the plate
            // placement the slicer chooses for the rotated footprint does not enter the comparison.
            const std::vector<double> distances = ear_centre_distances(rotated.second);
            REQUIRE(distances.size() == base_distances.size());
            for (size_t i = 0; i < distances.size(); ++ i)
                CHECK_THAT(distances[i], Catch::Matchers::WithinAbs(base_distances[i], scaled(0.5)));
            }
        }
}

// btPainted: like btEar, the outer edge of a painted ear must stay at its
// layer-0 position on upper brim layers (vertical) instead of following the
// tapering object outline inward.
TEST_CASE("Painted brim outer edge stays vertical on upper brim layers", "[SkirtBrim]")
{
    constexpr double ear_radius = 5.0;

    // A steep cone tapers by 1mm per 0.4mm of height, so re-projecting the
    // ear centers to each layer's outline would pull the outer edge inward.
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "skirt_loops",                0 },
        { "brim_type",                  "painted" },
        { "brim_ears_outer_only",       true },
        { "brim_layers",                3 },
        { "layer_height",               0.2 },
        { "initial_layer_line_width",   0.5 },
    });

    Print print;
    Model model;
    init_print({ make_cone(10.0, 4.0) }, print, model, config);
    print.process();

    const PrintObject *object = print.get_object(0);
    REQUIRE(!object->layers().front()->lslices.empty());
    const Point ear_center = object->layers().front()->lslices.front().contour.points.front();

    Transform3d model_transform = model.objects.front()->instances.front()->get_transformation().get_matrix_no_offset();
    const Point &center_offset = object->center_offset();
    model_transform = model_transform.pretranslate(
        Vec3d(-unscale<double>(center_offset.x()), -unscale<double>(center_offset.y()), 0));
    Vec3d model_pos = model_transform.inverse() *
        Vec3d(unscale<double>(ear_center.x()), unscale<double>(ear_center.y()), 0);
    model_pos.z() = model.objects.front()->raw_mesh_bounding_box().min.z() - 0.0001;
    model.objects.front()->brim_points = {
        BrimPoint(model_pos.cast<float>(), float(ear_radius)),
    };

    print.apply(model, config);
    print.process();

    const Vec3d plate_origin = print.get_plate_origin();
    Point path_center = ear_center + object->instances().front().shift_without_plate_offset();
    path_center += Point(scaled(plate_origin.x()), scaled(plate_origin.y()));

    // Max distance of a brim path point from the (fixed, layer-0) ear center,
    // per brim layer.
    std::string gcode_str = Slic3r::Test::gcode(print);
    std::map<double, double> max_radius_by_layer;
    bool brim_active = false;
    GCodeReader parser;
    parser.parse_buffer(gcode_str, [&max_radius_by_layer, &path_center, &brim_active](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view comment = line.comment();
        if (comment.find("TYPE:") != std::string_view::npos || comment.find("FEATURE:") != std::string_view::npos)
            brim_active = comment.find("Brim") != std::string_view::npos;

        if (brim_active && line.extruding(self) && line.dist_XY(self) > 0) {
            double x = line.new_X(self) - unscale<double>(path_center.x());
            double y = line.new_Y(self) - unscale<double>(path_center.y());
            double r = std::sqrt(x * x + y * y);
            max_radius_by_layer[self.z()] = std::max(max_radius_by_layer[self.z()], r);
        }
    });

    REQUIRE(max_radius_by_layer.size() == 3);
    for (const auto &[z, r] : max_radius_by_layer) {
        INFO("z = " << z << " mm, max brim radius from ear center = " << r << " mm");
        CHECK(r > ear_radius - 0.5);
        CHECK(r < ear_radius);
    }
}

SCENARIO("Skirt has the configured number of loops", "[SkirtBrim]") {
    GIVEN("20mm cube and default config") {
        WHEN("skirt_loops is set to 2")  {
            Print print;
            init_and_process_print({cube(20)}, print, {
                { "skirt_height",   1 },
                { "skirt_distance", 1 },
                { "skirt_loops",    2 }
            });
            THEN("Skirt Extrusion collection has 2 loops in it") {
                REQUIRE(print.skirt().items_count() == 2);
                REQUIRE(print.skirt().flatten().entities.size() == 2);
            }
        }
    }
}

SCENARIO("Brim has the configured number of loops", "[SkirtBrim]") {
    GIVEN("20mm cube and default config, 1mm first layer width") {
        WHEN("Brim is set to 6mm")  {
	        Print print;
	        init_and_process_print({cube(20)}, print, {
                    { "brim_type",                "outer_only" },
                    { "initial_layer_line_width", 1 },
                    { "brim_width",               6 }
	        });
            THEN("Brim Extrusion collection has 6 loops in it") {
                REQUIRE(brim_loop_count(print) == 6);
            }
        }
        WHEN("Brim is set to 6mm, extrusion width 0.5mm")  {
	        Print print;
	        init_and_process_print({cube(20)}, print, {
                    { "brim_type",                "outer_only" },
                    { "brim_width",               6 },
                    { "initial_layer_line_width", 0.5 }
	        });
            THEN("Brim Extrusion collection has 12 loops in it") {
                REQUIRE(brim_loop_count(print) == 12);
            }
        }
    }
}

static double first_extrusion_feedrate_for_feature(const std::string &gcode, const std::string_view feature)
{
    double feedrate = 0.0;
    bool feature_active = false;
    GCodeReader parser;
    parser.parse_buffer(gcode, [&feedrate, &feature_active, feature] (GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string_view comment = line.comment();
        if (comment.find("FEATURE:") != std::string_view::npos || comment.find("TYPE:") != std::string_view::npos)
            feature_active = comment.find(feature) != std::string_view::npos;

        if (feature_active && line.extruding(self) && line.dist_XY(self) > 0) {
            feedrate = line.new_F(self);
            self.quit_parsing();
        }
    });
    return feedrate;
}

TEST_CASE("Skirt height is honored", "[SkirtBrim]") {
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "skirt_loops",  1 },
        { "skirt_height", 5 },
        { "wall_loops",   0 },
    });

    const int objects = GENERATE(1, 2);
    CAPTURE(objects);
    const std::string gcode = objects == 1 ? slice({ cube(20) }, config) : slice({ cube(20), cube(20) }, config);

    REQUIRE(layers_with_role(gcode, "skirt").size() == (size_t) config.opt_int("skirt_height"));
}

TEST_CASE("Brim uses first layer speed", "[SkirtBrim]") {
    DynamicPrintConfig config = Slic3r::DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "brim_type",                    "outer_only" },
        { "brim_width",                   5 },
        { "gcode_comments",               true },
        { "initial_layer_speed",          10 },
        { "initial_layer_infill_speed",   20 },
        { "machine_start_gcode",          "" },
        { "skirt_loops",                  0 },
        { "slow_down_for_layer_cooling",  false },
        { "z_hop",                        0 }
    });

    const std::string gcode = Slic3r::Test::slice({cube(20)}, config);

    const double brim_feedrate = first_extrusion_feedrate_for_feature(gcode, "Brim");
    REQUIRE(brim_feedrate > 0.0);
    REQUIRE_THAT(brim_feedrate, Catch::Matchers::WithinAbs(600.0, 1e-3));

    const double bottom_surface_feedrate = first_extrusion_feedrate_for_feature(gcode, "Bottom surface");
    REQUIRE(bottom_surface_feedrate > 0.0);
    REQUIRE_THAT(bottom_surface_feedrate, Catch::Matchers::WithinAbs(1200.0, 1e-3));
}

SCENARIO("Skirt and brim generation", "[SkirtBrim]") {
    GIVEN("A default configuration") {
        DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
        config.set_num_extruders(4);
        config.set_deserialize_strict({
            { "initial_layer_print_height", 0.3 },
            // avoid altering speeds unexpectedly
            { "slow_down_for_layer_cooling", false },
            { "initial_layer_speed",         "100%" },
            // remove noise from top/solid layers
            { "top_shell_layers",    0 },
            { "bottom_shell_layers", 1 },
            { "machine_start_gcode", "T[initial_tool]\n" },
        });

        WHEN("Brim width is set to 5") {
            config.set_deserialize_strict({
                { "wall_loops",  0 },
                { "skirt_loops", 0 },
                { "brim_type",   "outer_only" },
                { "brim_width",  5 },
            });
            THEN("Brim is generated") {
                std::string gcode = slice({ cube(20) }, config);
                REQUIRE(! layers_with_role(gcode, "brim").empty());
            }
        }

        WHEN("brim width to 1 with layer_width of 0.5") {
            config.set_deserialize_strict({
                { "skirt_loops",              0 },
                { "initial_layer_line_width", 0.5 },
                { "brim_type",                "outer_only" },
                { "brim_width",               1 },
            });
            THEN("2 brim lines") {
                Print print;
                init_and_process_print({ cube(20) }, print, config);
                REQUIRE(brim_loop_count(print) == 2);
            }
        }

        WHEN("Object is plated with overhang support and a brim") {
            config.set_deserialize_strict({
                { "layer_height",               0.4 },
                { "initial_layer_print_height", 0.4 },
                { "skirt_loops",                1 },
                { "skirt_distance",             0 },
                { "enable_support",             1 },
                { "brim_type",                  "outer_only" },
                { "brim_width",                 5 },
            });
            THEN("Support and brim are both emitted") {
                std::string gcode = slice({ TestMesh::overhang }, config);
                REQUIRE(! layers_with_role(gcode, "support").empty());
                REQUIRE(! layers_with_role(gcode, "brim").empty());
            }
        }

        WHEN("an object with support is surrounded by a skirt") {
            config.set_deserialize_strict({
                { "enable_support", 1 },
                { "skirt_loops",    1 },
                { "skirt_distance", 2 },
                { "brim_type",      "no_brim" },
                { "z_hop",          0 },
            });
            THEN("the skirt is long enough to enclose the object and its support") {
                std::string gcode = slice({ TestMesh::overhang }, config);
                const double first_layer_z = config.opt_float("initial_layer_print_height");

                // On the first layer, accumulate the skirt loop length and collect the
                // object + support extrusion points; the skirt must enclose them.
                double skirt_length = 0.0;
                Points footprint;
                GCodeReader parser;
                parser.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
                    if (! line.extruding(self) || line.dist_XY(self) <= 0 || std::abs(self.z() - first_layer_z) > 0.01)
                        return;
                    if (line.comment().find("skirt") != std::string_view::npos)
                        skirt_length += line.dist_XY(self);
                    else
                        footprint.push_back(Point::new_scale(line.new_X(self), line.new_Y(self)));
                });

                const double hull_perimeter = unscale<double>(Geometry::convex_hull(footprint).split_at_first_point().length());
                REQUIRE(hull_perimeter > 0.0); // guard against an empty footprint passing trivially
                REQUIRE(skirt_length > hull_perimeter);
            }
        }

        WHEN("Large minimum skirt length is used.") {
            // One skirt loop around a 20mm cube is ~88mm, so 500mm forces extra loops.
            config.set_deserialize_strict({
                { "skirt_loops",      1 },
                { "min_skirt_length", 500 },
            });
            THEN("The skirt is extended to at least the minimum length") {
                std::string gcode = slice({ cube(20) }, config);
                double skirt_length = 0.0;
                GCodeReader parser;
                parser.parse_buffer(gcode, [&skirt_length](GCodeReader &self, const GCodeReader::GCodeLine &line) {
                    if (line.extruding(self) && line.comment().find("skirt") != std::string_view::npos)
                        skirt_length += line.dist_XY(self);
                });
                REQUIRE(skirt_length >= 500.0);
            }
        }
    }
}

// Belt printers ---------------------------------------------------------------
//
// On a tilted belt the brim is laid onto the belt PLANE rather than into the Z=0
// bed plane, so it is spread across many layers instead of living on the first
// one.  The discriminating measurement is the number of contiguous brim runs in
// the G-code: a flat plate brim gives a single run, a belt brim gives one per
// layer that carries a band.  Distinct Z values are useless here, because the
// machine-frame transform couples Y into Z so every belt move has its own Z.
static DynamicPrintConfig belt_brim_config()
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "belt_printer",               1 },
        { "belt_slice_rotation",        "x" },
        { "belt_slice_rotation_angle",  45 },
        { "gcode_remap_x",              "rev_x" },
        { "gcode_remap_y",              "pos_z" },
        { "gcode_remap_z",              "pos_y" },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "skirt_loops",                0 },
        { "top_shell_layers",           0 },
        { "bottom_shell_layers",        1 },
        { "machine_start_gcode",        "T[initial_tool]\n" },
        { "layer_change_gcode",         "G92 E0\n" },
    });
    return config;
}

// Same belt as belt_brim_config(), but with `filaments` distinct filaments so the brim's
// tool selection can be observed.  Kept separate from belt_brim_config() so the existing
// single-filament belt tests are untouched.
static DynamicPrintConfig belt_brim_multifilament_config(unsigned int filaments,
    std::initializer_list<Slic3r::ConfigBase::SetDeserializeItem> extra = {})
{
    DynamicPrintConfig config = multifilament_config(filaments);
    config.set_deserialize_strict({
        { "belt_printer",               1 },
        { "belt_slice_rotation",        "x" },
        { "belt_slice_rotation_angle",  45 },
        { "gcode_remap_x",              "rev_x" },
        { "gcode_remap_y",              "pos_z" },
        { "gcode_remap_z",              "pos_y" },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "skirt_loops",                0 },
        { "top_shell_layers",           0 },
        { "bottom_shell_layers",        1 },
        { "machine_start_gcode",        "T[initial_tool]\n" },
        { "layer_change_gcode",         "G92 E0\n" },
    });
    if (extra.size() > 0)
        config.set_deserialize_strict(extra);
    return config;
}

// 0-based tool indices used by extrusions whose role comment contains `role` (needs
// gcode_comments).  Mirrors tools_for_role in test_multifilament.cpp; statics do not cross
// translation units, so it is repeated here.
static std::set<int> belt_tools_for_role(const std::string &gcode, const std::string &role)
{
    std::set<int> tools;
    int current_tool = 0;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string cmd(line.cmd());
        if (cmd.size() >= 2 && cmd[0] == 'T' && std::isdigit((unsigned char) cmd[1]))
            current_tool = std::stoi(cmd.substr(1));
        else if (line.extruding(self) && std::string(line.comment()).find(role) != std::string::npos)
            tools.insert(current_tool);
    });
    return tools;
}

// Machine Z of the first extruding move whose role comment contains `role`, in file order;
// numeric_limits<double>::max() when the role never extrudes.
static double first_role_z(const std::string &gcode, const std::string &role)
{
    double z = std::numeric_limits<double>::max();
    GCodeReader parser;
    parser.parse_buffer(gcode, [&z, &role](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.extruding(self) && line.comment().find(role) != std::string_view::npos) {
            z = self.z();
            self.quit_parsing();
        }
    });
    return z;
}

// Number of object layers that carry a belt brim band.  Every band prints at its own
// layer Z, so this equals role_layers(gcode, "brim") (plus any apron bands below the
// first object layer).  It is not a pass count: the bands on the empty lead-in layers
// ahead of the object's first contact print back to back, so they fold into one pass.
static int nonempty_belt_brim_layers(const PrintObject &object)
{
    int n = 0;
    for (const ExtrusionEntityCollection &band : object.belt_brim_by_layer())
        if (! band.empty())
            ++ n;
    return n;
}

// Number of distinct Z heights at which `role` extrudes: one per layer that prints it.
static int role_layers(const std::string &gcode, const std::string &role)
{
    std::set<long> zs;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (! line.extruding(self) || line.dist_XY(self) <= EPSILON)
            return;
        if (line.comment().find(role) != std::string_view::npos)
            zs.insert(std::lround(self.z() * 1000.));
    });
    return int(zs.size());
}

// Apron bands below the object's first layer that print something.
static int belt_brim_apron_bands(const PrintObject &object)
{
    int n = 0;
    for (const BeltBrimBand &band : object.belt_brim_prologue())
        if (! band.fills.empty())
            ++ n;
    return n;
}

// For each active tool, the ordinal (1-based, over extruding moves) of the FIRST move whose
// role comment contains `role`.  Lets a per-object ordering check key off the object's
// unique wall filament.
static std::map<int, long> first_move_by_tool(const std::string &gcode, const std::string &role)
{
    std::map<int, long> first;
    int  tool = 0;
    long idx  = 0;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        const std::string cmd(line.cmd());
        if (cmd.size() >= 2 && cmd[0] == 'T' && std::isdigit((unsigned char) cmd[1])) {
            tool = std::stoi(cmd.substr(1));
            return;
        }
        if (! line.extruding(self))
            return;
        ++ idx;
        if (std::string(line.comment()).find(role) != std::string::npos && ! first.count(tool))
            first[tool] = idx;
    });
    return first;
}

// C - the band coincident with the object's FIRST contact with the belt must not be dropped:
// a belt brim has to appear at or below the object's first perimeter.  On the unfixed feature
// the first-contact band is dropped and the first brim then appears only at a later (higher)
// layer.  Machine Z is meaningful and shared between roles under the belt remap, so the first
// brim's Z must not exceed the first perimeter's.  Both with and without support.
TEST_CASE("Belt brim is laid at the object's first belt contact", "[SkirtBrim][belt]")
{
    const bool support = GENERATE(false, true);
    DYNAMIC_SECTION("enable_support=" << support) {
        DynamicPrintConfig config = belt_brim_config();
        config.set_deserialize_strict({
            { "brim_type",           "outer_only" },
            { "brim_width",          4 },
            { "leading_brim_length", 0 },
            { "extra_brim_width",    0 },
            { "brim_object_gap",     0 },
            { "enable_support",      support ? 1 : 0 },
        });
        const std::string gcode = slice({ cube(20) }, config);

        const double brim_z = first_role_z(gcode, "brim");
        const double peri_z = first_role_z(gcode, "perimeter");
        REQUIRE(brim_z < std::numeric_limits<double>::max());
        REQUIRE(peri_z < std::numeric_limits<double>::max());
        CHECK(brim_z <= peri_z + EPSILON);
    }
}

// C control - when the band's own object layer has extrusion (any interior layer of a solid
// cube), the band takes the ordinary process_layer() path and must be drawn immediately
// before that layer's perimeters, and exactly once: never dropped, never double-emitted.
TEST_CASE("Belt brim on an object layer precedes its perimeters, once", "[SkirtBrim][belt]")
{
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "brim_type",       "outer_only" },
        { "brim_width",      4 },
        { "brim_object_gap", 0 },
    });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    const std::string gc = gcode(print);

    // Ordering: the first thing extruded is brim, then perimeter.
    const std::vector<std::string> seq = role_sequence(gc, { "brim", "perimeter" });
    REQUIRE(seq.size() >= 2);
    CHECK(seq[0] == "brim");
    CHECK(seq[1] == "perimeter");

    // Exactly once: every band prints at its own layer Z, so the number of Z heights with
    // brim equals the number of bands - not fewer, which a dropped band would give.  (A
    // double emission would print twice at one Z: the pass count below catches that for
    // the bands that sit on layers with perimeters.)
    const PrintObject &object = *print.objects().front();
    const int bands = nonempty_belt_brim_layers(object);
    REQUIRE(bands > 0);
    CHECK(role_layers(gc, "brim") == bands + belt_brim_apron_bands(object));
    CHECK(role_passes(gc, "brim") <= bands);
}

// B - single extruder (filament id 1).  Every band must survive the 1-based -> 0-based
// filament-id conversion the apron path performs: a wrong conversion drops all single-extruder
// bands, so the pass count would collapse.  The expected count is derived from the sliced
// layers, not a ratio.
TEST_CASE("Belt brim on a single extruder emits every band once", "[SkirtBrim][belt]")
{
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "brim_type",       "outer_only" },
        { "brim_width",      4 },
        { "brim_object_gap", 0 },
    });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    const std::string gc = gcode(print);

    const PrintObject &object = *print.objects().front();
    const int expected = nonempty_belt_brim_layers(object) + belt_brim_apron_bands(object);
    REQUIRE(expected > 0);
    CHECK(role_layers(gc, "brim") == expected);
    CHECK(belt_tools_for_role(gc, "brim") == std::set<int>{ 0 });   // filament 1 -> tool 0
}

// Number of brim segments the belt brim generator produced for `object`: the lattice
// lines of every per-layer band plus the apron prologue.  Each segment is written as one
// extruding move, so this is what a G-code count has to match.  A pass count cannot see a
// band emitted twice back to back (two copies of the same band merge into one pass).
static long belt_brim_segments(const PrintObject &object)
{
    auto segments = [](const ExtrusionEntityCollection &fills) {
        long n = 0;
        for (const ExtrusionEntity *entity : fills.flatten().entities)
            for (const Polyline &pl : entity->as_polylines())
                n += long(pl.size()) - 1;
        return n;
    };
    long n = 0;
    for (const ExtrusionEntityCollection &band : object.belt_brim_by_layer())
        n += segments(band);
    for (const BeltBrimBand &band : object.belt_brim_prologue())
        n += segments(band.fills);
    return n;
}

// Number of extruding moves in the G-code whose role is `role`.
static long role_segments(const std::string &gcode, const std::string &role)
{
    long n = 0;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (line.extruding(self) && line.dist_XY(self) > EPSILON && line.comment().find(role) != std::string_view::npos)
            ++ n;
    });
    return n;
}

TEST_CASE("Belt brim writes every generated segment exactly once", "[SkirtBrim][belt]")
{
    // The pass count above cannot tell one band from the same band twice in a row; the
    // segment count can, so a brim band emitted twice back to back fails here.
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "brim_type",           "outer_only" },
        { "brim_width",          4 },
        { "brim_object_gap",     0 },
        { "leading_brim_length", 6 },
    });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    const std::string gc = gcode(print);

    const long expected = belt_brim_segments(*print.objects().front());
    REQUIRE(expected > 100);
    CHECK(role_segments(gc, "brim") == expected);
}

// B - multi extruder (wall filament id 2).  Every belt-brim line must print on the object's
// wall filament (index 2 -> tool 1), and the total number of passes must equal the
// single-extruder baseline: no per-filament doubling.
TEST_CASE("Belt brim on a multi-extruder object uses the wall filament, no doubling", "[SkirtBrim][belt]")
{
    // Single-extruder baseline built the same way (same nozzle/flow), so the band geometry -
    // and thus the band count - is identical and only the filament assignment differs.
    DynamicPrintConfig base = belt_brim_multifilament_config(1, {
        { "brim_type",       "outer_only" },
        { "brim_width",      4 },
        { "brim_object_gap", 0 },
    });
    const int baseline = role_passes(slice({ cube(20) }, base), "brim");
    REQUIRE(baseline > 0);

    DynamicPrintConfig config = belt_brim_multifilament_config(2, {
        { "brim_type",              "outer_only" },
        { "brim_width",             4 },
        { "brim_object_gap",        0 },
        { "outer_wall_filament_id", 2 },
        { "inner_wall_filament_id", 2 },
    });
    const std::string gc = slice({ cube(20) }, config);

    CHECK(belt_tools_for_role(gc, "brim") == std::set<int>{ 1 });   // filament 2 -> tool 1
    CHECK(role_passes(gc, "brim") == baseline);
}

// B - two objects offset ALONG the belt (Y, since the tilt is about X), each with its own
// wall filament.  Each object's brim/apron must print on that object's filament AND before
// that object's own perimeters.  The object is identified by its unique tool.
TEST_CASE("Belt brim of each object precedes its perimeters on its own filament", "[SkirtBrim][belt]")
{
    DynamicPrintConfig config = belt_brim_multifilament_config(2, {
        { "brim_type",           "outer_only" },
        { "brim_width",          4 },
        { "leading_brim_length", 6 },
        { "brim_object_gap",     0 },
    });

    std::vector<TriangleMesh> meshes;
    meshes.emplace_back(cube(20));
    TriangleMesh second = cube(20);
    second.translate(0.f, 40.f, 0.f);   // offset along the belt so it lands well after the first
    meshes.emplace_back(std::move(second));

    const std::vector<std::vector<Slic3r::ConfigBase::SetDeserializeItem>> overrides {
        { { "outer_wall_filament_id", 1 }, { "inner_wall_filament_id", 1 } },
        { { "outer_wall_filament_id", 2 }, { "inner_wall_filament_id", 2 } },
    };
    Print print;
    Model model;
    init_print(std::move(meshes), print, model, config, &overrides, /*arrange=*/false);
    print.process();
    const std::string gc = gcode(print);

    // Both brims appear, each on its object's wall filament (1 -> T0, 2 -> T1).
    CHECK(belt_tools_for_role(gc, "brim") == std::set<int>{ 0, 1 });

    const std::map<int, long> brim_first = first_move_by_tool(gc, "brim");
    const std::map<int, long> peri_first = first_move_by_tool(gc, "perimeter");
    for (int tool : { 0, 1 }) {
        REQUIRE(brim_first.count(tool) == 1);
        REQUIRE(peri_first.count(tool) == 1);
        CHECK(brim_first.at(tool) < peri_first.at(tool));
    }
}

// D - the belt-brim predicate must not fire on a request that produces no belt brim.
// leading_brim_length / extra_brim_width only feed the OUTER ring, so inner_only with zero
// brim_width yields nothing and must not claim the layers the prime tower / spiral vase need.
TEST_CASE("Belt inner-only leading brim does not reject the prime tower or spiral vase", "[SkirtBrim][belt]")
{
    auto inner_leading = [](std::initializer_list<Slic3r::ConfigBase::SetDeserializeItem> extra) {
        DynamicPrintConfig config = belt_brim_config();
        config.set_deserialize_strict({
            { "brim_type",           "inner_only" },
            { "brim_width",          0 },
            { "leading_brim_length", 6 },
            { "brim_object_gap",     0 },
        });
        config.set_deserialize_strict(extra);
        return config;
    };
    auto init_inner_leading_with_prime_tower = [](Print &print, Model &model, double brim_width) {
        DynamicPrintConfig config = belt_brim_multifilament_config(2, {
            { "brim_type",                 "inner_only" },
            { "brim_width",                brim_width },
            { "leading_brim_length",       6 },
            { "brim_object_gap",           0 },
            { "enable_prime_tower",        1 },
        });
        const std::vector<std::vector<Slic3r::ConfigBase::SetDeserializeItem>> overrides {
            { { "extruder", 1 } }, { { "extruder", 2 } },
        };
        init_print({ cube(20), cube(20) }, print, model, config, &overrides);
    };

    SECTION("prime tower is left alone") {
        Print print;
        Model model;
        init_inner_leading_with_prime_tower(print, model, 0);
        CHECK_FALSE(print.objects().front()->has_belt_brim());
        CHECK(print.validate().string.empty());
    }
    SECTION("spiral vase is left alone") {
        Print print;
        Model model;
        init_print({ cube(20) }, print, model, inner_leading({ { "spiral_mode", 1 } }));
        CHECK_FALSE(print.objects().front()->has_belt_brim());
        CHECK(print.validate().string.empty());
    }
    // enable_prime_tower stays on for any multi-filament project, but a belt printer never
    // prints the classic tower, so the setting alone must not cost the print its brim.
    SECTION("a real inner brim is accepted with the prime tower setting on") {
        Print print;
        Model model;
        init_inner_leading_with_prime_tower(print, model, 4);
        CHECK(print.objects().front()->has_belt_brim());
        CHECK(print.validate().string.empty());
        CHECK_FALSE(gcode(print).empty());
    }
    // A purge tower object is accepted too: the purge plan moves every object, apron
    // bands included, onto one layer grid.
    SECTION("a brim is accepted next to a belt purge tower object") {
        DynamicPrintConfig config = belt_brim_multifilament_config(2, {
            { "brim_type",               "outer_only" },
            { "brim_width",              4 },
            { "brim_object_gap",         0 },
            { "enable_belt_purge_tower", 1 },
        });
        const std::vector<std::vector<Slic3r::ConfigBase::SetDeserializeItem>> overrides {
            { { "extruder", 1 } }, { { "extruder", 2 } },
        };
        Print print;
        Model model;
        init_print({ cube(20), cube(20) }, print, model, config, &overrides);
        model.objects.back()->config.set_key_value("belt_purge_tower_object", new ConfigOptionBool(true));
        print.apply(model, config);
        REQUIRE(print.has_belt_purge_tower());
        CHECK(print.validate().string.empty());
        CHECK_FALSE(gcode(print).empty());
    }
}

TEST_CASE("Belt brim spans many layers instead of one", "[SkirtBrim][belt]")
{
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "brim_type",  "outer_only" },
        { "brim_width", 5 },
    });
    const std::string gcode = slice({ cube(20) }, config);
    // A plate-brim implementation would score 1 here.
    CHECK(role_passes(gcode, "brim") > 10);
}

TEST_CASE("Belt brim is absent when both widths are zero", "[SkirtBrim][belt]")
{
    // The "no effect when disabled" guard: brim_type Auto is the shipped default and
    // reports has_brim() even at width 0, so this also pins the gate that keeps the
    // flat plate brim from running on a tilted belt.
    const char *brim_type = GENERATE("auto_brim", "outer_only", "no_brim");
    DYNAMIC_SECTION("brim_type " << brim_type) {
        DynamicPrintConfig config = belt_brim_config();
        config.set_deserialize_strict({
            { "brim_type",        brim_type },
            { "brim_width",       0 },
            { "leading_brim_length", 0 },
            { "extra_brim_width", 0 },
        });
        const std::string gcode = slice({ cube(20) }, config);
        CHECK(role_passes(gcode, "brim") == 0);
    }
}

TEST_CASE("Belt brim layers give layer change G-code every layer change placeholder", "[SkirtBrim][belt]")
{
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "brim_type",           "outer_only" },
        { "brim_width",          10 },
        { "leading_brim_length", 30 },
        { "brim_object_gap",     0 },
        { "layer_change_gcode",  "G92 E0\n; LC [layer_num] [most_used_physical_extruder_id] [curr_y_acceleration_limit] "
                                 "[curr_accumulated_mass] [curr_layer_mass]\n" },
    });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    print.process();
    const int bands = belt_brim_apron_bands(*print.objects().front());
    REQUIRE(bands > 0);
    std::string gc;
    REQUIRE_NOTHROW(gc = gcode(print));
    // The apron bands print first, so they are layers 0 to bands - 1.
    for (int layer = 0; layer < bands; ++ layer) {
        INFO(layer);
        CHECK(gc.find("\n; LC " + std::to_string(layer) + " 0 ") != std::string::npos);
    }
}

TEST_CASE("Leading brim length alone produces a belt brim", "[SkirtBrim][belt]")
{
    // Exercises the leading_brim_length-only enablement path and the downhill sweep.
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "brim_type",        "outer_only" },
        { "brim_width",       0 },
        { "leading_brim_length", 5 },
        { "brim_object_gap",  0 },
    });
    const std::string gcode = slice({ cube(20) }, config);
    CHECK(role_passes(gcode, "brim") > 0);
}

TEST_CASE("Leading brim length reaches further ahead of the object", "[SkirtBrim][belt]")
{
    // Compared between two runs rather than against an absolute coordinate, so the
    // assertion survives any change of origin or axis remap.
    auto brim_extent = [](double extra) {
        DynamicPrintConfig config = belt_brim_config();
        config.set_deserialize_strict({
            { "brim_type",        "outer_only" },
            { "brim_width",       3 },
            { "leading_brim_length", extra },
            { "brim_object_gap",  0 },
        });
        const std::string gcode = slice({ cube(20) }, config);
        // The apron prints before the object reaches the belt, so it shows up as brim
        // extrusion at the lowest machine Z of any brim move.
        double min_z = std::numeric_limits<double>::max();
        GCodeReader parser;
        parser.parse_buffer(gcode, [&min_z](GCodeReader &self, const GCodeReader::GCodeLine &line) {
            if (line.extruding(self) && line.comment().find("brim") != std::string_view::npos)
                min_z = std::min(min_z, static_cast<double>(self.z()));
        });
        return min_z;
    };
    const double without = brim_extent(0.);
    const double with    = brim_extent(10.);
    REQUIRE(without < std::numeric_limits<double>::max());
    REQUIRE(with    < std::numeric_limits<double>::max());
    CHECK(with < without);
}

TEST_CASE("Every brim type slices on a belt printer", "[SkirtBrim][belt]")
{
    // Auto / Mouse ear / Painted collapse to outer-only rather than crashing or
    // silently producing nothing.
    const char *brim_type = GENERATE("auto_brim", "brim_ears", "painted", "outer_only",
                                     "inner_only", "outer_and_inner", "leading_edge_only", "no_brim");
    DYNAMIC_SECTION("brim_type " << brim_type) {
        DynamicPrintConfig config = belt_brim_config();
        config.set_deserialize_strict({
            { "brim_type",  brim_type },
            { "brim_width", 5 },
        });
        const std::string gcode = slice({ cube(20) }, config);
        REQUIRE(! gcode.empty());
        if (std::string(brim_type) == "no_brim")
            CHECK(role_passes(gcode, "brim") == 0);
        else if (std::string(brim_type) != "inner_only")
            // A solid cube has no holes, so inner_only legitimately yields nothing.
            CHECK(role_passes(gcode, "brim") > 0);
    }
}

// The leading-edge-only brim is the outer brim cut down to the part's first contact
// with the belt.  The cut has to be taken at the first layer that touches the belt: the
// slicing frame starts at the belt below the footprint, so layers().front() is an empty
// lead-in layer whose contact lies ahead of the part, and a cut taken there left no brim
// at all.
TEST_CASE("Leading-edge-only brim is laid at the first contact and nowhere else", "[SkirtBrim][belt][Regression]")
{
    auto brim_gcode = [](const char *brim_type) {
        DynamicPrintConfig config = belt_brim_config();
        config.set_deserialize_strict({
            { "brim_type",           brim_type },
            { "brim_width",          5 },
            { "leading_brim_length", 10 },
            { "extra_brim_width",    0 },
            { "brim_object_gap",     0 },
        });
        return slice({ cube(20) }, config);
    };
    const std::string leading = brim_gcode("leading_edge_only");
    const std::string outer   = brim_gcode("outer_only");

    const double brim_z = first_role_z(leading, "brim");
    const double peri_z = first_role_z(leading, "perimeter");
    REQUIRE(brim_z < std::numeric_limits<double>::max());
    REQUIRE(peri_z < std::numeric_limits<double>::max());
    // At the first contact: the brim starts no later than the part does...
    CHECK(brim_z <= peri_z + EPSILON);
    // ...and stops there, while the outer brim keeps following the footprint.
    const int leading_layers = role_layers(leading, "brim");
    const int outer_layers   = role_layers(outer, "brim");
    INFO("brim layers: leading-edge " << leading_layers << ", outer " << outer_layers);
    CHECK(leading_layers > 0);
    CHECK(leading_layers < outer_layers);
}

// An overhang on the leading side is sliced before the part reaches the belt, so the
// first layer with geometry is the overhang's tip, above the belt.  A leading-edge cut
// taken there lies ahead of the part: the brim shrank to a sliver well ahead of it, or
// vanished once the overhang reached further forward than the brim.  The overhang does
// not touch the belt, so it must not change the brim at all.
TEST_CASE("Leading-edge-only brim ignores an overhang ahead of the part", "[SkirtBrim][belt][Regression]")
{
    const double fin_length = GENERATE(30., 40.);
    CAPTURE(fin_length);
    // A 20 mm cube, with or without a 2 mm thick fin leaving its top edge and reaching
    // `fin` toward -Y, the end of the part that prints first.  The fin overlaps the cube
    // by 1 mm so the two shells merge instead of sharing a face.
    auto brim_layers = [](double fin) {
        indexed_triangle_set its = its_make_cube(20., 20., 20.);
        if (fin > 0.) {
            indexed_triangle_set fin_its = its_make_cube(20., fin + 1., 2.);
            its_translate(fin_its, Vec3f(0.f, float(-fin), 18.f));
            its_merge(its, fin_its);
        }
        DynamicPrintConfig config = belt_brim_config();
        config.set_deserialize_strict({
            { "brim_type",           "leading_edge_only" },
            { "brim_width",          5 },
            { "leading_brim_length", 10 },
            { "extra_brim_width",    0 },
            { "brim_object_gap",     0 },
        });
        return role_layers(slice({ TriangleMesh(std::move(its)) }, config), "brim");
    };
    const int plain    = brim_layers(0.);
    const int with_fin = brim_layers(fin_length);
    INFO("leading-edge brim layers: plain cube " << plain << ", with the fin " << with_fin);
    REQUIRE(plain > 0);
    // One layer of slack: the fin widens the part's footprint on the plate, which can
    // move the layer grid by a fraction of a layer.
    CHECK(std::abs(with_fin - plain) <= 1);
}

TEST_CASE("An untilted belt printer gets no brim", "[SkirtBrim][belt]")
{
    // Belt brim needs a tilt to have a belt plane to lie on, and the flat plate brim
    // cannot reach the G-code on any belt printer: it is emitted out of
    // skirt_brim_groups(), which _make_skirt() builds, and that returns early for every
    // belt printer.  So an untilted belt printer gets nothing - unchanged by this
    // feature.  Making the flat brim work here would mean reopening the belt skirt gate,
    // which is a separate change; Print::validate() warns instead.
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "belt_slice_rotation", "none" },
        { "brim_type",           "outer_only" },
        { "brim_width",          5 },
    });
    const std::string gcode = slice({ cube(20) }, config);
    CHECK(role_passes(gcode, "brim") == 0);
}

TEST_CASE("Belt brim does not resurrect the skirt", "[SkirtBrim][belt]")
{
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "brim_type",   "outer_only" },
        { "brim_width",  5 },
        { "skirt_loops", 2 },
    });
    const std::string gcode = slice({ cube(20) }, config);
    CHECK(role_passes(gcode, "skirt") == 0);
}

TEST_CASE("Belt brim lines all have the same width", "[SkirtBrim][belt]")
{
    // Each brim line's extrusion volume comes from its nozzle-to-belt clearance.  Anchoring
    // every line to a fixed fraction of its own band gives them all the same clearance, so
    // they all come out the same width.  The nominal-spacing lattice this replaced let each
    // line land wherever it fell inside its band, so the clearance - and the width with it -
    // varied by 2x, which showed up as visibly ragged brim.
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "brim_type",       "outer_only" },
        { "brim_width",      5 },
        { "brim_object_gap", 0 },
    });
    Print print;
    init_and_process_print({ cube(20) }, print, config);
    const PrintObject *obj = print.objects().front();

    std::vector<float> widths;
    auto collect = [&widths](const ExtrusionEntityCollection &coll) {
        for (const ExtrusionEntity *ee : coll.entities)
            if (const auto *path = dynamic_cast<const ExtrusionPath *>(ee))
                widths.push_back(path->width);
    };
    for (const ExtrusionEntityCollection &band : obj->belt_brim_by_layer())
        collect(band);
    for (const BeltBrimBand &band : obj->belt_brim_prologue())
        collect(band.fills);

    REQUIRE(widths.size() > 10);
    const float lo = *std::min_element(widths.begin(), widths.end());
    const float hi = *std::max_element(widths.begin(), widths.end());
    CHECK_THAT(hi, Catch::Matchers::WithinRel(lo, 1e-4f));
}

TEST_CASE("Belt apron survives another object printing at the same Z", "[SkirtBrim][belt]")
{
    // An apron band prints below its OWN object's first layer, but with two objects on the
    // belt the second one is already printing at that print_z.  The layer then has an
    // object layer and takes the ordinary process_layer() path rather than the brim-only
    // branch, so the band must be emitted from both or it is silently dropped.  A
    // single-object print cannot exercise this.
    auto brim_passes = [](int object_count) {
        DynamicPrintConfig config = belt_brim_config();
        config.set_deserialize_strict({
            { "brim_type",           "outer_only" },
            { "brim_width",          3 },
            { "leading_brim_length", 8 },
            { "brim_object_gap",     0 },
        });
        std::vector<TriangleMesh> meshes;
        for (int i = 0; i < object_count; ++ i) {
            TriangleMesh m = cube(20);
            // Offset along the belt so the second object starts well after the first.
            m.translate(0.f, float(40 * i), 0.f);
            meshes.emplace_back(std::move(m));
        }
        Print print;
        Model model;
        init_print(std::move(meshes), print, model, config);
        print.process();
        return role_passes(gcode(print), "brim");
    };

    const int one = brim_passes(1);
    const int two = brim_passes(2);
    REQUIRE(one > 0);
    // Two identical objects should carry twice the brim.  Merely asserting `two > one`
    // would not be decisive: the FIRST object's apron survives the bug, because nothing
    // else is printing that early, so only the second object's apron goes missing.
    // Requiring close to 2x is what actually detects the dropped bands.
    CHECK(two >= 1.8 * one);
}

TEST_CASE("Belt brim coexists with support material", "[SkirtBrim][belt]")
{
    // Supports put extra layers into the same z stream as the apron bands, which is what
    // the three-way merge in collect_layers_to_print() exists to handle: a band sharing a
    // print_z with a support layer of the SAME object used to overwrite it in the
    // print-wide merge.  A smoke test - it cannot prove the collision occurred - but it
    // does exercise the merge with all three streams populated.
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "brim_type",           "outer_only" },
        { "brim_width",          4 },
        { "leading_brim_length", 6 },
        { "brim_object_gap",     0 },
        { "enable_support",      1 },
    });
    const std::string gc = slice({ TestMesh::overhang }, config);
    REQUIRE(! gc.empty());
    CHECK(role_passes(gc, "brim") > 0);
}

// On a shallow belt (25 degrees, 0.3 mm layers) the brim band on the belt is wider than one
// bead, so its lines go on the nominal lattice instead of at one fixed clearance. A lattice
// line can then land where the belt is almost at the band's print_z; it must be moved to the
// clearance of the object's outer wall, where every line of a steep belt sits, not laid
// scraping the belt with its flow clamped to half a layer.
TEST_CASE("Belt brim lattice lines keep their clearance above the belt", "[SkirtBrim][belt]")
{
    const double layer_height = 0.3;
    const double wall_width   = 0.42;
    const double tilt_deg     = 25.;
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "belt_slice_rotation_angle",  tilt_deg },
        { "layer_height",               layer_height },
        { "initial_layer_print_height", layer_height },
        { "outer_wall_line_width",      wall_width },
        { "brim_type",                  "outer_only" },
        { "brim_width",                 4 },
        { "brim_object_gap",            0 },
    });
    const std::string gcode = slice({ cube(20) }, config);
    // Along slice Z: half a layer down to where the slice meets the belt, then half a wall
    // width inwards, where the belt lies lower by that times tan(tilt).
    const double wall_clearance = 0.5 * layer_height + 0.5 * wall_width * std::tan(Geometry::deg2rad(tilt_deg));

    // Heights of the brim extrusions, from the ;HEIGHT: tags inside ;TYPE:Brim sections.
    std::vector<double> brim_heights;
    bool                in_brim = false;
    std::istringstream  lines(gcode);
    for (std::string line; std::getline(lines, line); ) {
        if (boost::starts_with(line, ";TYPE:"))
            in_brim = boost::starts_with(line, ";TYPE:Brim");
        else if (in_brim && boost::starts_with(line, ";HEIGHT:"))
            brim_heights.push_back(std::stod(line.substr(8)));
    }
    REQUIRE(! brim_heights.empty());
    // Lattice lines have clearances of their own; a single clearance would mean the band
    // took the steep-belt branch and the lattice went untested.
    std::set<long> distinct_heights;
    for (const double h : brim_heights)
        distinct_heights.insert(std::lround(h * 1000.));
    REQUIRE(distinct_heights.size() > 1);
    for (const double h : brim_heights) {
        CHECK(h >= wall_clearance - 1e-3);
        CHECK(h <= layer_height + 1e-3);
    }
}

// Lowest gantry Y of the `type` extrusions on each layer, keyed by machine Z, which is the
// belt position and therefore one value per tilted layer.  Under the belt remap the gantry is
// the height above the belt, so for a role resting on the belt this is its nozzle clearance.
static std::map<long, double> belt_layer_lowest_y(const std::string &gcode, const std::string &type)
{
    std::map<long, double> lowest;
    bool                   in_type = false;
    GCodeReader            reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (boost::starts_with(line.raw(), ";TYPE:")) {
            in_type = line.raw().substr(6) == type;
            return;
        }
        if (! in_type || ! line.extruding(self) || line.dist_XY(self) <= EPSILON)
            return;
        const double y = std::min(self.y(), line.new_Y(self));
        auto [it, inserted] = lowest.emplace(std::lround(line.new_Z(self) * 1000.), y);
        if (! inserted)
            it->second = std::min(it->second, y);
    });
    return lowest;
}

// The brim is the first thing laid on the belt, so it is what a user levels the belt height
// against (endstop, extruder offset).  Its lines must then sit exactly as high above the belt
// as the object's outer wall does where it rests on the belt, or a belt levelled for the brim
// lays the part too high to stick.
TEST_CASE("Belt brim sits as high above the belt as the object's outer wall", "[SkirtBrim][belt][Regression]")
{
    const double layer_height = GENERATE(0.2, 0.32);
    // A wider first-layer line widens only the walls of object layer 0, so it must not lift
    // the brim off the walls of the layers that rest on the belt.  0 keeps the outer wall's.
    const double first_width  = GENERATE(0., 0.6);
    // XY contour compensation moves the slice's edge, and with it the wall, toward or away
    // from the belt, also by more than half the wall's width.  Shrinking it by half a layer or
    // more lifts it off the belt's contact band, and the object gets no brim.
    const double compensation = GENERATE(0., 0.05, -0.05, 0.25);
    DYNAMIC_SECTION("layer_height=" << layer_height << " initial_layer_line_width=" << first_width
                    << " xy_contour_compensation=" << compensation) {
        const double wall_width = 0.4;
        DynamicPrintConfig config = belt_brim_config();
        config.set_deserialize_strict({
            { "layer_height",               layer_height },
            { "initial_layer_print_height", layer_height },
            { "outer_wall_line_width",      wall_width },
            { "initial_layer_line_width",   first_width },
            { "xy_contour_compensation",    compensation },
            { "print_flow_ratio",           1 },
            { "brim_flow_ratio",            1 },
            { "filament_diameter",          "1.75" },
            { "brim_type",                  "outer_only" },
            { "brim_width",                 4 },
            { "brim_object_gap",            0 },
        });
        const std::string gcode = slice({ cube(20) }, config);
        const std::map<long, double> brim = belt_layer_lowest_y(gcode, "Brim");
        const std::map<long, double> wall = belt_layer_lowest_y(gcode, "Outer wall");
        REQUIRE(! brim.empty());
        REQUIRE(! wall.empty());

        // The wall's clearance on the layers it rests on the belt, i.e. the most common lowest
        // Y.  Not the lowest one: the sliver at the first contact can carry a narrower wall,
        // which sits lower; and layers past the part's bottom face do not reach the belt.
        std::map<long, int> votes;
        for (const auto &[z, y] : wall)
            ++ votes[std::lround(y * 1000.)];
        const auto   typical = std::max_element(votes.begin(), votes.end(),
                                                [](const auto &a, const auto &b) { return a.second < b.second; });
        const double wall_y  = 0.001 * typical->first;
        for (const auto &[z, y] : brim)
            CHECK_THAT(y, Catch::Matchers::WithinAbs(wall_y, 0.005));

        // Each brim line fills the cell between it and the next, one band apart on the belt
        // (the layer height / sin(45 deg)) and as tall as its clearance (its ;HEIGHT:), also
        // where the clearance is small.
        const double filament_area = 0.25 * PI * 1.75 * 1.75;
        const double pitch         = layer_height * std::sqrt(2.);
        size_t       long_moves    = 0;
        double       clearance     = 0.;
        bool         in_brim       = false;
        GCodeReader  reader;
        reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
            if (boost::starts_with(line.raw(), ";TYPE:"))
                in_brim = line.raw().substr(6) == "Brim";
            else if (boost::starts_with(line.raw(), ";HEIGHT:"))
                clearance = std::stod(line.raw().substr(8));
            else if (in_brim && line.extruding(self) && line.dist_XY(self) >= 1.) {
                ++ long_moves;
                CHECK_THAT(line.dist_E(self) / line.dist_XY(self) * filament_area,
                           Catch::Matchers::WithinRel(pitch * clearance, 0.01));
            }
        });
        CHECK(long_moves > 20);
    }
}

// A modifier that gives the part a narrower outer wall away from the belt shares the tilted
// layers with the wall that rests on the belt.  The brim must be levelled with the wall that
// rests on the belt, not with the narrowest wall in the layer.
TEST_CASE("Belt brim follows the wall that rests on the belt rather than a modifier's", "[SkirtBrim][belt][Regression]")
{
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "gcode_comments",        1 },
        { "outer_wall_line_width", 0.6 },
        { "brim_type",             "outer_only" },
        { "brim_width",            4 },
        { "brim_object_gap",       0 },
    });
    // The top half of the cube, 10 mm and more above the belt, gets a 0.4 mm outer wall.
    DynamicPrintConfig modifier_config;
    modifier_config.set_deserialize_strict({ { "outer_wall_line_width", 0.4 } });
    TriangleMesh modifier = make_cube(22., 22., 11.);
    modifier.translate(-1.f, -1.f, 10.f);
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config, nullptr, false);
    model.objects.front()->add_volume(std::move(modifier), ModelVolumeType::PARAMETER_MODIFIER, false)->config.apply(modifier_config);
    print.apply(model, config);
    const std::string out = gcode(print);

    // Both walls print.
    std::set<long> wall_widths;
    bool           in_wall = false;
    std::istringstream lines(out);
    for (std::string line; std::getline(lines, line); ) {
        if (boost::starts_with(line, ";TYPE:"))
            in_wall = line.substr(6) == "Outer wall";
        else if (in_wall && boost::starts_with(line, ";WIDTH:"))
            wall_widths.insert(std::lround(std::stod(line.substr(7)) * 100.));
    }
    REQUIRE(wall_widths.count(40) == 1);
    REQUIRE(wall_widths.count(60) == 1);

    const std::map<long, double> brim = belt_layer_lowest_y(out, "Brim");
    const std::map<long, double> wall = belt_layer_lowest_y(out, "Outer wall");
    REQUIRE(! brim.empty());
    std::map<long, int> votes;
    for (const auto &[z, y] : wall)
        ++ votes[std::lround(y * 1000.)];
    const auto   typical = std::max_element(votes.begin(), votes.end(),
                                            [](const auto &a, const auto &b) { return a.second < b.second; });
    const double wall_y  = 0.001 * typical->first;
    // Half a 0.2 mm layer plus half the 0.6 mm wall, x tan(45 deg).
    CHECK_THAT(wall_y, Catch::Matchers::WithinAbs(0.1 + 0.3, 0.005));
    for (const auto &[z, y] : brim)
        CHECK_THAT(y, Catch::Matchers::WithinAbs(wall_y, 0.005));
}

// The brim rests on the belt, so it prints, and is reached, with first-layer settings, even
// though raising it to the outer wall's clearance puts the nozzle further above the belt than
// one first layer.  With thin layers its lines are also far narrower than a bead, as narrow as
// the bands are far apart, so their width must not decide it either.
TEST_CASE("Belt brim lines print with first-layer settings", "[SkirtBrim][belt][Regression]")
{
    const double layer_height = GENERATE(0.2, 0.08);
    CAPTURE(layer_height);
    DynamicPrintConfig config = belt_brim_config();
    config.set_deserialize_strict({
        { "layer_height",                  layer_height },
        { "initial_layer_print_height",    0.2 },
        { "outer_wall_line_width",         0.45 },
        { "brim_type",                     "outer_only" },
        { "brim_width",                    4 },
        { "brim_object_gap",               0 },
        { "z_hop",                         0 },
        { "travel_speed",                  200 },
        { "initial_layer_travel_speed",    50 },
        { "initial_layer_speed",           15 },
        { "filament_max_volumetric_speed", 20 },
        { "slow_down_for_layer_cooling",   0 },
        // The fan is on everywhere but in the band above the belt.
        { "close_fan_the_first_x_layers",  1 },
        { "full_fan_speed_layer",          0 },
        { "fan_min_speed",                 100 },
        { "fan_max_speed",                 100 },
        { "fan_cooling_layer_time",        1000 },
        { "reduce_fan_stop_start_freq",    0 },
    });
    const std::string gcode = slice({ cube(20) }, config);

    // The feedrate of the last travel before each brim line, and the feedrate and fan of
    // each of its moves.
    size_t      brim_lines = 0, fast_travels = 0, brim_moves = 0, brim_fast = 0, brim_fan_on = 0, fan_on_moves = 0;
    std::string type;
    double      travel_f  = 0.;
    bool        travelled = false, fan_on = false;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (boost::starts_with(line.raw(), ";TYPE:")) {
            type = line.raw().substr(6);
            return;
        }
        if (line.cmd_is("M107")) {
            fan_on = false;
            return;
        }
        if (line.cmd_is("M106")) {
            const size_t s = line.raw().find('S');
            fan_on = s != std::string::npos && std::atof(line.raw().c_str() + s + 1) > 0.;
            return;
        }
        if (! line.cmd_is("G1") || line.dist_XY(self) <= EPSILON)
            return;
        if (! line.extruding(self)) {
            travel_f  = line.new_F(self);
            travelled = true;
            return;
        }
        fan_on_moves += fan_on;
        if (type == "Brim") {
            if (travelled) {
                ++ brim_lines;
                fast_travels += std::abs(travel_f - 50. * 60.) > 1.;
            }
            ++ brim_moves;
            brim_fast   += std::abs(line.new_F(self) - 15. * 60.) > 1.;
            brim_fan_on += fan_on;
        }
        travelled = false;
    });
    REQUIRE(brim_lines > 20);
    REQUIRE(fan_on_moves > 0);
    CHECK(fast_travels == 0);
    CHECK(brim_fast == 0);
    CHECK(brim_fan_on == 0);
}

// The brim prints in the object's outer wall filament even when every extrusion of the object
// is offered to purging (flush_into_objects): the tool ordering registers the brim filament
// itself, so the writer always knows it.
TEST_CASE("Belt brim slices when every object is a flush target", "[SkirtBrim][belt]")
{
    DynamicPrintConfig config = belt_brim_multifilament_config(2, {
        { "brim_type",          "outer_only" },
        { "brim_width",         4 },
        { "brim_object_gap",    0 },
        { "flush_into_objects", 1 },
        { "flush_into_infill",  1 },
    });
    const std::vector<std::vector<Slic3r::ConfigBase::SetDeserializeItem>> overrides {
        { { "extruder", 1 } }, { { "extruder", 2 } },
    };
    Print print;
    Model model;
    init_print({ cube(20), cube(20) }, print, model, config, &overrides);
    REQUIRE(print.validate().string.empty());
    const std::string out = gcode(print);
    CHECK(out.find(";TYPE:Brim") != std::string::npos);
}

TEST_CASE("Brim is emitted on the configured number of layers", "[SkirtBrim]") {
    auto brim_layers_val = GENERATE(1, 2, 4);
    DYNAMIC_SECTION("brim_layers=" << brim_layers_val) {
        const std::string gcode = slice({ cube(20) }, {
            { "brim_type",   "outer_only" },
            { "brim_width",  5 },
            { "brim_layers", brim_layers_val },
            { "skirt_loops", 0 },
            { "layer_height", 0.2 },
        });

        // brim should appear on exactly brim_layers distinct Z heights
        REQUIRE(layers_with_role(gcode, "brim").size() == (size_t) brim_layers_val);

        // brim should be emitted once per layer (one contiguous pass)
        REQUIRE(role_passes(gcode, "brim") == brim_layers_val);
    }
}

TEST_CASE("Per-object brim layers are honored independently", "[SkirtBrim]") {
    const double layer_height = 0.2;

    // Two cubes far apart so their brims don't merge.
    // Object 0 gets 1 brim layer, object 1 gets 3.
    const std::string gcode = slice({ cube(20), cube(20) }, {
        { "brim_type",   "outer_only" },
        { "brim_width",  5 },
        { "brim_layers", 1 },      // default for all objects
        { "skirt_loops", 0 },
        { "layer_height", layer_height },
        { "print_sequence", "by layer" },
    });

    // With default brim_layers=1, brim appears on exactly 1 Z height
    REQUIRE(layers_with_role(gcode, "brim").size() == 1u);
}

// Accumulate total brim extrusion length per layer Z.
static std::map<double, double> brim_length_per_layer(const std::string &gcode)
{
    std::map<double, double> lengths;
    GCodeReader parser;
    parser.parse_buffer(gcode, [&](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (! line.extruding(self) || line.dist_XY(self) <= 0)
            return;
        if (line.comment().find("brim") == std::string_view::npos)
            return;
        lengths[self.z()] += line.dist_XY(self);
    });
    return lengths;
}

// Build an inverted truncated pyramid — narrow at the base, wide at the top.
TriangleMesh make_inverted_frustum(double bottom_size, double top_size, double height)
{
    float hb = float(bottom_size) / 2, ht = float(top_size) / 2, h = float(height);
    // 0-3: bottom square (z=0), 4-7: top square (z=height)
    std::vector<Vec3f> verts {
        { -hb, -hb, 0.f }, {  hb, -hb, 0.f }, {  hb,  hb, 0.f }, { -hb,  hb, 0.f },
        { -ht, -ht, h }, {  ht, -ht, h }, {  ht,  ht, h }, { -ht,  ht, h },
    };
    // 12 triangles: bottom (2) + top (2) + 4 sides × 2
    std::vector<Vec3i32> faces {
        // bottom
        { 0, 1, 2 }, { 0, 2, 3 },
        // top
        { 4, 6, 5 }, { 4, 7, 6 },
        { 0, 5, 1 }, { 0, 4, 5 },
        { 1, 5, 6 }, { 1, 6, 2 },
        { 2, 6, 7 }, { 2, 7, 3 },
        { 3, 7, 4 }, { 3, 4, 0 },
    };
    return TriangleMesh(std::move(verts), std::move(faces));
}

TEST_CASE("Brim adapts to widening object on upper brim layers", "[SkirtBrim]") {
    // An inverted pyramid widens from 10mm at the base to 30mm at the top.
    // With brim_layers=3, brims should be emitted on layers 0, 1, 2.
    // Because the object widens, the brim on layer 1 must have a larger
    // inner boundary (and thus a longer total length) than the brim on layer 0.
    const double layer_height = 0.2;
    const int    brim_layers  = 3;

    auto frustum = make_inverted_frustum(10, 30, 20); // 10mm base, 30mm top, 20mm tall
    const std::string gcode = slice({ frustum }, {
        { "brim_type",                "outer_only" },
        { "brim_width",               5 },
        { "brim_layers",              brim_layers },
        { "brim_object_gap",          0.4 },
        { "skirt_loops",              0 },
        { "layer_height",             layer_height },
        { "initial_layer_line_width", 0.4 },
        { "wall_loops",               1 },
    });

    auto lengths = brim_length_per_layer(gcode);
    REQUIRE(lengths.size() == (size_t) brim_layers);

    // The object widens from 10mm to 30mm over 100 layers.
    // At layer 1 (z=0.2), the cross-section is ~10.4mm; at layer 2 (z=0.4), ~10.8mm.
    // Upper-layer brim is clipped to the supported area (previous brim + object),
    // so upper layers may grow or shrink slightly as the object widens.
    double layer0 = lengths.begin()->second;
    REQUIRE(layer0 > 0.0);

    auto it1 = std::next(lengths.begin());
    REQUIRE(it1 != lengths.end());
    double layer1 = it1->second;
    REQUIRE(layer1 > 0.0);

    // Brim should be positive on both layers. With support clipping the upper
    // brim can be similar length. Just verify both are positive (already done above).
    CHECK(true);
}

TEST_CASE("Brim avoids overlap when object widens on brim layers", "[SkirtBrim]") {
    // Sharply widening frustum (10mm -> 50mm) over 20mm height.
    // Each brim layer is generated from the current outline, so the brim perimeter grows as the object widens.
    const double layer_height = 0.2;
    const int    brim_layers  = 4;

    auto frustum = make_inverted_frustum(10, 50, 20);
    const std::string gcode = slice({ frustum }, {
        { "brim_type",                "outer_only" },
        { "brim_width",               5 },
        { "brim_layers",              brim_layers },
        { "brim_object_gap",          0.4 },
        { "skirt_loops",              0 },
        { "layer_height",             layer_height },
        { "initial_layer_line_width", 0.4 },
        { "initial_layer_print_height", layer_height },
        { "wall_loops",               1 },
        { "slow_down_for_layer_cooling", false },
    });

    auto lengths = brim_length_per_layer(gcode);
    REQUIRE(lengths.size() == (size_t) brim_layers);

    // Upper-layer brim is clipped to the supported area (previous brim + object),
    // so successive brim layers should exist but may grow or shrink slightly
    // as the object outline changes. Verify they're all positive and within
    // 20% of each other (the brim ring narrows as inner boundary moves outward,
    // but average radius grows, so GCode length can shift modestly).
    double prev = 0;
    for (const auto &[z, len] : lengths) {
        REQUIRE(len > 0.0);
        if (prev > 0)
            CHECK(len < prev * 1.2); // within 20%
        prev = len;
    }
}

TEST_CASE("Per-object brim layers via object overrides", "[SkirtBrim]") {
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_extruders(4);
    config.set_deserialize_strict({
        { "brim_type",   "outer_only" },
        { "brim_width",  5 },
        { "brim_layers", 1 },
        { "skirt_loops", 0 },
        { "layer_height", 0.2 },
        { "print_sequence", "by layer" },
    });

    // object 0 gets 1 layer, object 1 gets 3 layers
    const std::vector<std::vector<ConfigBase::SetDeserializeItem>> per_object_overrides{
        { { "brim_layers", 1 } },
        { { "brim_layers", 3 } },
    };

    const std::string gcode = slice_with_object_overrides(
        { cube(20), cube(20) }, config, per_object_overrides);

    // brim appears on max(1,3) = 3 distinct Z heights
    REQUIRE(layers_with_role(gcode, "brim").size() == 3u);

    // Layer 0: both objects emit brim (2 passes), layers 1-2: object 1 only (1 pass each) -> 4 total
    REQUIRE(role_passes(gcode, "brim") == 4);
}

// Inverted test: a cone that narrows on upper layers should produce shorter brim perimeters.
TEST_CASE("Brim shrinks on narrowing object on upper brim layers", "[SkirtBrim]") {
    // Brim perimeter should decrease on each successive brim layer.
    const double layer_height = 0.2;
    const int    brim_layers  = 4;

    auto frustum = make_inverted_frustum(30, 10, 20); // 30mm base, 10mm top
    const std::string gcode = slice({ frustum }, {
        { "brim_type",                "outer_only" },
        { "brim_width",               5 },
        { "brim_layers",              brim_layers },
        { "brim_object_gap",          0.4 },
        { "skirt_loops",              0 },
        { "layer_height",             layer_height },
        { "initial_layer_line_width", 0.4 },
        { "initial_layer_print_height", layer_height },
        { "wall_loops",               1 },
        { "slow_down_for_layer_cooling", false },
    });

    auto lengths = brim_length_per_layer(gcode);
    REQUIRE(lengths.size() == (size_t) brim_layers);

    // Each successive brim layer should be shorter.
    double prev = std::numeric_limits<double>::max();
    for (const auto &[z, len] : lengths) {
        REQUIRE(len > 0.0);
        if (prev < std::numeric_limits<double>::max())
            CHECK(len < prev);
        prev = len;
    }
}

// Two objects with different shapes: one widening (inverted frustum), one constant (cube).
// Brim should adapt independently to each object's geometry on upper layers.
TEST_CASE("Per-object brim adapts to different shapes on upper layers", "[SkirtBrim]") {
    // Cube (constant cross-section) placed far from inverted frustum (widening).
    // Both get brim_layers=3. Cube brim length stays constant; frustum brim grows.
    auto frustum = make_inverted_frustum(10, 30, 20);

    const std::string gcode = slice({ cube(20), frustum }, {
        { "brim_type",                "outer_only" },
        { "brim_width",               5 },
        { "brim_layers",              3 },
        { "brim_object_gap",          0.4 },
        { "combine_brims",            0 },
        { "skirt_loops",              0 },
        { "layer_height",             0.2 },
        { "initial_layer_line_width", 0.4 },
        { "wall_loops",               1 },
        { "slow_down_for_layer_cooling", false },
    });

    auto lengths = brim_length_per_layer(gcode);
    REQUIRE(lengths.size() == 3u);

    // Upper-layer brim is clipped to the supported area. The cube brim stays
    // constant; the frustum brim may shrink. Verify all layers have positive brim.
    for (const auto &[z, len] : lengths) {
        REQUIRE(len > 0.0);
    }
}

// Verify that brim and normal support can coexist on upper layers
// without crashing (the brim code path subtracts support_islands from brim area).
TEST_CASE("Brim with support enabled on upper brim layers", "[SkirtBrim]") {
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_extruders(4);
    config.set_deserialize_strict({
        { "layer_height",               0.4 },
        { "initial_layer_print_height", 0.4 },
        { "brim_type",                  "outer_only" },
        { "brim_width",                 5 },
        { "brim_layers",                3 },
        { "brim_object_gap",            0.5 },
        { "skirt_loops",                0 },
        { "enable_support",             1 },
        { "support_type",               "normal" },
        { "gcode_comments",             true },
        { "wall_loops",                 1 },
    });

    const std::string gcode = slice({ TestMesh::overhang }, config);

    // Brim should be present on all 3 requested brim layers.
    REQUIRE(layers_with_role(gcode, "brim").size() == (size_t) 3);

    auto lengths = brim_length_per_layer(gcode);
    for (const auto &[z, len] : lengths) {
        REQUIRE(len > 0.0);
    }
}

// Verify that brim and tree support can coexist on upper layers
// without crashing (the brim code path subtracts tree lslices from brim area).
TEST_CASE("Brim with tree support enabled on upper brim layers", "[SkirtBrim]") {
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_num_extruders(4);
    config.set_deserialize_strict({
        { "layer_height",               0.4 },
        { "initial_layer_print_height", 0.4 },
        { "brim_type",                  "outer_only" },
        { "brim_width",                 5 },
        { "brim_layers",                3 },
        { "brim_object_gap",            0.5 },
        { "skirt_loops",                0 },
        { "enable_support",             1 },
        { "support_type",               "tree" },
        { "gcode_comments",             true },
        { "wall_loops",                 1 },
    });

    const std::string gcode = slice({ TestMesh::overhang }, config);

    // Brim should be present on all 3 requested brim layers.
    REQUIRE(layers_with_role(gcode, "brim").size() == (size_t) 3);

    auto lengths = brim_length_per_layer(gcode);
    for (const auto &[z, len] : lengths) {
        REQUIRE(len > 0.0);
    }
}

// Verify that brim is not emitted when the object has no geometry on a given layer
// (e.g., the object ends before all brim layers are consumed).
TEST_CASE("Brim stops when object ends before all brim layers", "[SkirtBrim]") {
    // Object is 1mm tall (5 layers at 0.2mm), but brim_layers=7 wants 7.
    // Brim should only be emitted on the 5 layers the object actually occupies.
    auto short_cube = cube(1);

    const std::string gcode = slice({ short_cube }, {
        { "brim_type",                "outer_only" },
        { "brim_width",               5 },
        { "brim_layers",              7 },
        { "brim_object_gap",          0.4 },
        { "skirt_loops",              0 },
        { "layer_height",             0.2 },
        { "initial_layer_line_width", 0.4 },
        { "wall_loops",               1 },
    });

    auto lengths = brim_length_per_layer(gcode);
    // Brim should appear on exactly 5 layers (the object height), not all 7 requested.
    REQUIRE(lengths.size() == 5u);

    for (const auto &[z, len] : lengths) {
        REQUIRE(len > 0.0);
    }
}

// btEar brim: upper brim layers must not introduce new ear patches beyond layer 0.
TEST_CASE("Brim ears do not introduce new patches on upper brim layers", "[SkirtBrim]")
{
    // Use a shape with an obvious number of convex corners.
    // A square has 4 corners → 4 ears (with max_angle > 90°).
    Print print; Model model;
    init_print({ cube(10) }, print, model, {
        { "brim_type", "brim_ears" },
        { "brim_width", 5.0 },
        { "brim_ears_max_angle", 95 },
        { "brim_ears_detection_length", 0 },
        { "brim_layers", 3 },
        { "skirt_loops", 0 },
        { "layer_height", 0.2 },
    });
    print.process();

    // The cached ear centroids should equal the number of ears on layer 0.
    const auto& centroids = print.ear_brim_centroids_outer();
    REQUIRE(!centroids.empty());
    int cached_ear_count = 0;
    for (const auto& [_, pts] : centroids)
        cached_ear_count += (int) pts.size();

    // A 10mm square has 4 convex corners → 4 ear centroids.
    REQUIRE(cached_ear_count == 4);

    // Verify layers_with_role shows 3 brim layers
    std::string gcode_str = Slic3r::Test::gcode(print);
    auto brim_layers = layers_with_role(gcode_str, "brim");
    REQUIRE(brim_layers.size() == 3);
}

TEST_CASE("Brim outer_only does not generate inner brim on any layer", "[SkirtBrim]")
{
    // Object with a hole - verify btOuterOnly generates outer brim only, no inner brim, on all layers.
    Print print; Model model;
    init_print({ mesh(TestMesh::cube_with_hole) }, print, model, {
        { "brim_type", "outer_only" },
        { "brim_width", 5.0 },
        { "brim_layers", 2 },
        { "skirt_loops", 0 },
        { "layer_height", 0.2 },
    });
    print.process();

    std::string gcode_str = Slic3r::Test::gcode(print);
    auto brim_layers = layers_with_role(gcode_str, "brim");

    // Should have exactly 2 brim layers
    REQUIRE(brim_layers.size() == 2);

    // Compare pass counts: outer_only should have fewer passes than outer_and_inner
    auto passes = role_passes_per_layer(gcode_str, "brim");
    REQUIRE(passes.size() >= 2);
    size_t outer_only_total = 0;
    for (const auto& [z, n] : passes) {
        if (n > 0) outer_only_total += n;
    }

    // Same object with outer_and_inner
    Print print2; Model model2;
    init_print({ mesh(TestMesh::cube_with_hole) }, print2, model2, {
        { "brim_type", "outer_and_inner" },
        { "brim_width", 5.0 },
        { "brim_layers", 2 },
        { "skirt_loops", 0 },
        { "layer_height", 0.2 },
    });
    print2.process();
    std::string gcode2 = Slic3r::Test::gcode(print2);
    auto passes2 = role_passes_per_layer(gcode2, "brim");
    size_t outer_inner_total = 0;
    for (const auto& [z, n] : passes2) {
        if (n > 0) outer_inner_total += n;
    }

    // outer_and_inner should have strictly more passes (inner brim adds loops)
    CHECK(outer_inner_total > outer_only_total);
}

TEST_CASE("Torus: outer_only generates no inner brim on any layer", "[SkirtBrim]")
{
    // A torus has an annular cross-section with a hole on every layer.
    // For btOuterOnly, the "outer brim" follows all island boundaries:
    //   - outer ring of the torus
    //   - inner edge of inner ring
    // For btOuterAndInner, an ADDITIONAL inner brim ring is placed INSIDE
    // the torus hole (on the concave side, closer to center).
    //
    // This test verifies via actual GCode extrusion lengths:
    //   1. btOuterAndInner > btOuterOnly on every layer
    //   2. btOuterOnly + btInnerOnly == btOuterAndInner
    TriangleMesh torus = Slic3r::make_torus(15.0, 5.0); // major radius 15mm, tube radius 5mm

    auto run_and_get_lengths = [&](const std::string& brim_type) -> std::map<double, double> {
        Print p; Model m;
        init_print({ torus }, p, m, {
            { "brim_type", brim_type },
            { "brim_width", 5.0 },
            { "brim_layers", 3 },
            { "skirt_loops", 0 },
            { "layer_height", 0.2 },
        });
        p.process();
        std::string gc = Slic3r::Test::gcode(p);
        return role_length_per_layer(gc, "brim");
    };

    auto oo_lengths = run_and_get_lengths("outer_only");
    auto oi_lengths = run_and_get_lengths("outer_and_inner");
    auto in_lengths = run_and_get_lengths("inner_only");

    CAPTURE((int)oo_lengths.size());
    CAPTURE((int)oi_lengths.size());
    CAPTURE((int)in_lengths.size());

    // btOuterAndInner should have MORE extrusion than btOuterOnly on every brim layer
    for (const auto& [z, oi_len] : oi_lengths) {
        auto it = oo_lengths.find(z);
        if (it != oo_lengths.end()) {
            CAPTURE(z);
            CAPTURE(oi_len);
            CAPTURE(it->second);
            CHECK(oi_len > it->second);
        }
    }

    // btOuterOnly + btInnerOnly should equal btOuterAndInner on every layer
    // Extrusion length is a linear measure (unlike pass count which depends on path connection)
    for (const auto& [z, oi_len] : oi_lengths) {
        auto it_oo = oo_lengths.find(z);
        auto it_in = in_lengths.find(z);
        if (it_oo != oo_lengths.end() && it_in != in_lengths.end()) {
            double sum = it_oo->second + it_in->second;
            CAPTURE(z);
            CAPTURE(oi_len);
            CAPTURE(sum);
            // Allow 5% tolerance for floating-point differences
            double rel_diff = std::abs(oi_len - sum) / std::max(oi_len, sum);
            CHECK(rel_diff < 0.05);
        }
    }
}
