#include <catch2/catch_all.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include <libslic3r/TriangleMesh.hpp>
#include <libslic3r/MeshBoolean.hpp>
#include <libslic3r/BoundingBox.hpp>
#include <libslic3r/Model.hpp>
#include <libslic3r/Point.hpp>
#include <libslic3r/libslic3r.h>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

using namespace Slic3r;

TEST_CASE("CGAL and TriangleMesh conversions", "[MeshBoolean]") {
    TriangleMesh sphere = make_sphere(1.);
    
    auto cgalmesh_ptr = MeshBoolean::cgal::triangle_mesh_to_cgal(sphere);
    
    REQUIRE(cgalmesh_ptr);
    REQUIRE(! MeshBoolean::cgal::does_self_intersect(*cgalmesh_ptr));
    
    TriangleMesh M = MeshBoolean::cgal::cgal_to_triangle_mesh(*cgalmesh_ptr);
    
    REQUIRE(M.its.vertices.size() == sphere.its.vertices.size());
    REQUIRE(M.its.indices.size() == sphere.its.indices.size());
    
    REQUIRE(M.volume() == Catch::Approx(sphere.volume()));
    
    REQUIRE(! MeshBoolean::cgal::does_self_intersect(M));
}

TEST_CASE("CGAL volume checks ignore unreferenced vertices", "[MeshBoolean][Regression]") {
    indexed_triangle_set mesh = its_make_cube(10., 10., 10.);
    // Leave isolated vertices before, between, and after the vertices used by faces.
    mesh.vertices.insert(mesh.vertices.begin(), Vec3f(-1.f, -1.f, -1.f));
    mesh.vertices.insert(mesh.vertices.begin() + 4, Vec3f(5.f, 5.f, 5.f));
    mesh.vertices.emplace_back(20.f, 20.f, 20.f);
    for (Vec3i32 &face : mesh.indices)
        for (int i = 0; i < 3; ++i)
            face[i] += face[i] >= 3 ? 2 : 1;

    auto cgal_mesh = MeshBoolean::cgal::triangle_mesh_to_cgal(mesh);
    REQUIRE(cgal_mesh);
    REQUIRE(MeshBoolean::cgal::does_bound_a_volume(*cgal_mesh));
    REQUIRE_FALSE(MeshBoolean::cgal::does_self_intersect(*cgal_mesh));

    TriangleMesh result = MeshBoolean::cgal::cgal_to_triangle_mesh(*cgal_mesh);
    REQUIRE(result.its.indices.size() == mesh.indices.size());
    for (const Vec3i32 &face : result.its.indices)
        for (int i = 0; i < 3; ++i) {
            REQUIRE(face[i] >= 0);
            REQUIRE(static_cast<std::size_t>(face[i]) < result.its.vertices.size());
        }
    REQUIRE_THAT(result.volume(), Catch::Matchers::WithinRel(1000., 1e-6));
}

TEST_CASE("CGAL volume checks reject open meshes with unreferenced vertices", "[MeshBoolean][Regression]") {
    indexed_triangle_set mesh = its_make_cube(10., 10., 10.);
    mesh.indices.pop_back();
    mesh.vertices.emplace_back(20.f, 20.f, 20.f);

    auto cgal_mesh = MeshBoolean::cgal::triangle_mesh_to_cgal(mesh);
    REQUIRE(cgal_mesh);
    REQUIRE_FALSE(MeshBoolean::cgal::does_bound_a_volume(*cgal_mesh));
}

TEST_CASE("mcut difference handles source splits between cuts", "[MeshBoolean]") {
    TriangleMesh body = make_cube(30., 10., 10.);

    TriangleMesh tool;

    // First cut splits the source into two disconnected components.
    TriangleMesh slab = make_cube(2., 12., 20.);
    slab.translate(Vec3f(14.f, -1.f, -5.f));
    its_merge(tool.its, slab.its);

    // These cuts must still be applied after the source has been split.
    TriangleMesh left_hole = make_cube(4., 4., 20.);
    left_hole.translate(Vec3f(3.f, 3.f, -5.f));
    its_merge(tool.its, left_hole.its);

    TriangleMesh right_hole = make_cube(4., 4., 20.);
    right_hole.translate(Vec3f(21.f, 3.f, -5.f));
    its_merge(tool.its, right_hole.its);

    std::vector<TriangleMesh> result;
    MeshBoolean::mcut::make_boolean(body, tool, result, "A_NOT_B");

    REQUIRE(result.size() == 1);

    const std::vector<indexed_triangle_set> components =
        its_split(result.front().its);

    REQUIRE(components.size() == 2);

    // 3000 - 200 - 160 - 160 = 2480.
    REQUIRE_THAT(
        result.front().volume(),
        Catch::Matchers::WithinRel(2480., 1e-3)
    );
}

// A box part of the given size, centered at center in the coordinates of the object.
static ModelVolume *add_box_part(ModelObject &object, const Vec3d &size, const Vec3d &center)
{
    ModelVolume *volume = object.add_volume(make_cube(size.x(), size.y(), size.z()));
    volume->set_offset(center);
    return volume;
}

static BoundingBoxf3 bounding_box_in_object(const ModelVolume &volume)
{
    TriangleMesh mesh = volume.mesh();
    mesh.transform(volume.get_matrix());
    return mesh.bounding_box();
}

// What the Mesh Boolean gizmo does with two parts of one object: both meshes go to the coordinates of the object,
// the boolean runs there, and the result becomes a new part in place of the source, no lower than the two parts.
static ModelVolume *boolean_of_two_parts(ModelObject &object, const ModelVolume &source, const ModelVolume &tool, const std::string &operation)
{
    TriangleMesh source_mesh = source.mesh();
    source_mesh.transform(source.get_matrix());
    TriangleMesh tool_mesh = tool.mesh();
    tool_mesh.transform(tool.get_matrix());

    std::vector<TriangleMesh> result;
    MeshBoolean::mcut::make_boolean(source_mesh, tool_mesh, result, operation);
    REQUIRE(result.size() == 1);
    ModelVolume *volume = object.add_volume_from_object_mesh(source, std::move(result.front()));
    object.raise_volume_to_bottom_of(*volume, {&source, &tool});
    return volume;
}

// The lowest point of a part in the world coordinates of the first instance of its object.
static double lowest_point(const ModelObject &object, const ModelVolume &volume)
{
    TriangleMesh mesh = volume.mesh();
    mesh.transform(object.instances.front()->get_matrix() * volume.get_matrix());
    return mesh.bounding_box().min.z();
}

// mcut nudges the tool by a few microns when the two meshes are not in general position, so a result is only that exact.
// A result placed by the wrong offset is off by millimeters.
static constexpr double part_boolean_tolerance = 0.01;

static void check_box(const BoundingBoxf3 &box, const Vec3d &min, const Vec3d &max)
{
    const double tolerance = part_boolean_tolerance;
    CHECK_THAT(box.min.x(), Catch::Matchers::WithinAbs(min.x(), tolerance));
    CHECK_THAT(box.min.y(), Catch::Matchers::WithinAbs(min.y(), tolerance));
    CHECK_THAT(box.min.z(), Catch::Matchers::WithinAbs(min.z(), tolerance));
    CHECK_THAT(box.max.x(), Catch::Matchers::WithinAbs(max.x(), tolerance));
    CHECK_THAT(box.max.y(), Catch::Matchers::WithinAbs(max.y(), tolerance));
    CHECK_THAT(box.max.z(), Catch::Matchers::WithinAbs(max.z(), tolerance));
}

struct PartBooleanCase
{
    const char *operation;
    // Expected bounding box of the result in the coordinates of the object.
    Vec3d       min;
    Vec3d       max;
};

TEST_CASE("Mesh boolean result of two parts stays where the parts are", "[MeshBoolean][Regression]") {
    // The tool covers the +X end of the source and overhangs it in Y and Z, so no operation gives a result
    // whose bounding box is centered on the offset of the source.
    const PartBooleanCase expected = GENERATE(
        PartBooleanCase{"UNION",        Vec3d(20.,  5., -5.), Vec3d(50., 35., 25.)},
        PartBooleanCase{"A_NOT_B",      Vec3d(20., 10.,  0.), Vec3d(35., 30., 20.)},
        PartBooleanCase{"INTERSECTION", Vec3d(35., 10.,  0.), Vec3d(40., 30., 20.)});
    CAPTURE(expected.operation);

    Model        model;
    ModelObject *object = model.add_object();
    // x 20..40, y 10..30, z 0..20
    const ModelVolume *source = add_box_part(*object, Vec3d(20., 20., 20.), Vec3d(30., 20., 10.));
    // x 35..50, y 5..35, z -5..25
    const ModelVolume *tool = add_box_part(*object, Vec3d(15., 30., 30.), Vec3d(42.5, 20., 10.));

    const ModelVolume *result = boolean_of_two_parts(*object, *source, *tool, expected.operation);

    check_box(bounding_box_in_object(*result), expected.min, expected.max);
}

TEST_CASE("Mesh boolean result of a rotated and scaled part stays where the parts are", "[MeshBoolean][Regression]") {
    const PartBooleanCase expected = GENERATE(
        PartBooleanCase{"UNION",        Vec3d(20., 10., 0.), Vec3d(40., 40., 20.)},
        PartBooleanCase{"A_NOT_B",      Vec3d(25., 10., 5.), Vec3d(35., 25., 15.)},
        PartBooleanCase{"INTERSECTION", Vec3d(25., 25., 5.), Vec3d(35., 30., 15.)});
    CAPTURE(expected.operation);

    Model        model;
    ModelObject *object = model.add_object();
    // A 10 mm cube stretched to 20 mm along its own X, then turned a quarter around Z: x 25..35, y 10..30, z 5..15
    ModelVolume *source = add_box_part(*object, Vec3d(10., 10., 10.), Vec3d(30., 20., 10.));
    source->set_scaling_factor(Vec3d(2., 1., 1.));
    source->set_rotation(Vec3d(0., 0., 0.5 * PI));
    check_box(bounding_box_in_object(*source), Vec3d(25., 10., 5.), Vec3d(35., 30., 15.));
    // x 20..40, y 25..40, z 0..20: covers the +Y end of the source and overhangs it in X and Z
    const ModelVolume *tool = add_box_part(*object, Vec3d(20., 15., 20.), Vec3d(30., 32.5, 10.));

    const ModelVolume *result = boolean_of_two_parts(*object, *source, *tool, expected.operation);

    check_box(bounding_box_in_object(*result), expected.min, expected.max);
}

TEST_CASE("Mesh boolean hole through a part leaves the part's offset unchanged", "[MeshBoolean]") {
    Model        model;
    ModelObject *object = model.add_object();
    const Vec3d  center(30., 20., 10.);
    const ModelVolume *source = add_box_part(*object, Vec3d(20., 20., 20.), center);
    // A 5 mm square hole along Z through the middle of the source: its bounding box does not change.
    const ModelVolume *tool = add_box_part(*object, Vec3d(5., 5., 30.), center);

    const ModelVolume *result = boolean_of_two_parts(*object, *source, *tool, "A_NOT_B");

    const double tolerance = part_boolean_tolerance;
    CHECK_THAT(result->get_offset().x(), Catch::Matchers::WithinAbs(center.x(), tolerance));
    CHECK_THAT(result->get_offset().y(), Catch::Matchers::WithinAbs(center.y(), tolerance));
    CHECK_THAT(result->get_offset().z(), Catch::Matchers::WithinAbs(center.z(), tolerance));
    // 20^3 - 5 * 5 * 20
    CHECK_THAT(its_volume(result->mesh().its), Catch::Matchers::WithinRel(7500., 1e-3));
}

TEST_CASE("Mesh boolean result takes the settings of the source part but not its transformation", "[MeshBoolean]") {
    Model        model;
    ModelObject *object = model.add_object();
    ModelVolume *source = add_box_part(*object, Vec3d(10., 10., 10.), Vec3d(30., 20., 10.));
    source->set_scaling_factor(Vec3d(2., 1., 1.));
    source->set_rotation(Vec3d(0., 0., 0.5 * PI));
    source->set_type(ModelVolumeType::NEGATIVE_VOLUME);
    source->set_material_id("7");
    source->config.set("extruder", 2);
    const ModelVolume *tool = add_box_part(*object, Vec3d(20., 15., 20.), Vec3d(30., 32.5, 10.));

    const ModelVolume *result = boolean_of_two_parts(*object, *source, *tool, "A_NOT_B");

    CHECK(result->type() == ModelVolumeType::NEGATIVE_VOLUME);
    CHECK(result->material_id() == "7");
    REQUIRE(result->config.has("extruder"));
    CHECK(result->config.extruder() == 2);
    CHECK(result->id() != source->id());

    // The rotation and the scale of the source are baked into the result's mesh, so the result carries neither.
    const double tolerance = 1e-9;
    CHECK_THAT(result->get_rotation().norm(), Catch::Matchers::WithinAbs(0., tolerance));
    CHECK_THAT((result->get_scaling_factor() - Vec3d::Ones()).norm(), Catch::Matchers::WithinAbs(0., tolerance));
    CHECK_THAT((result->get_mirror() - Vec3d::Ones()).norm(), Catch::Matchers::WithinAbs(0., tolerance));
}

TEST_CASE("Mesh boolean union in an object turned upside down does not reach below its parts", "[MeshBoolean][Regression]") {
    Model        model;
    ModelObject *object = model.add_object();
    object->add_instance();
    // z 0..10 and z 0..20 in the object. Upside down, the tall part rests on the bed with its z = 20 face.
    const ModelVolume *low  = add_box_part(*object, Vec3d(20., 20., 10.), Vec3d(20., 15., 5.));
    const ModelVolume *tall = add_box_part(*object, Vec3d(20., 20., 20.), Vec3d(10., 10., 10.));
    object->instances.front()->set_rotation(Vec3d(PI, 0., 0.));
    object->invalidate_bounding_box();
    object->ensure_on_bed();
    const double bottom = lowest_point(*object, *tall);
    REQUIRE_THAT(bottom, Catch::Matchers::WithinAbs(0., 1e-5));

    // The parts share the plane z = 0, so mcut nudges the tool, here the tall part. Its nudge points up in the object,
    // which is down on the bed for this object, by more than the micron that makes an object count as sinking.
    const ModelVolume *result = boolean_of_two_parts(*object, *low, *tall, "UNION");

    CHECK(lowest_point(*object, *result) > bottom - 2. * EPSILON);
    CHECK(lowest_point(*object, *result) >= SINKING_Z_THRESHOLD);
}

struct InstancePose
{
    Vec3d  rotation;
    double scale;
};

TEST_CASE("A part reaching below the parts it was made of is raised to their bottom", "[MeshBoolean][Model]") {
    const InstancePose pose = GENERATE(
        InstancePose{Vec3d(0., 0., 0.), 1.},
        InstancePose{Vec3d(PI, 0., 0.), 1.},
        InstancePose{Vec3d(PI / 6., PI / 4., 0.), 2.});
    CAPTURE(pose.rotation.x(), pose.rotation.y(), pose.scale);

    Model        model;
    ModelObject *object = model.add_object();
    ModelInstance *instance = object->add_instance();
    instance->set_rotation(pose.rotation);
    instance->set_scaling_factor(Vec3d(pose.scale, pose.scale, pose.scale));
    const ModelVolume *part = add_box_part(*object, Vec3d(20., 20., 20.), Vec3d(10., 10., 10.));
    // The same box, 2 microns lower on the bed.
    const Vec3d   down   = instance->get_matrix().linear().inverse() * Vec3d(0., 0., -0.002);
    ModelVolume  *result = add_box_part(*object, Vec3d(20., 20., 20.), part->get_offset() + down);
    REQUIRE_THAT(lowest_point(*object, *part) - lowest_point(*object, *result), Catch::Matchers::WithinAbs(0.002, 1e-5));

    object->raise_volume_to_bottom_of(*result, {part});

    CHECK_THAT(lowest_point(*object, *result), Catch::Matchers::WithinAbs(lowest_point(*object, *part), 1e-5));
    // Straight up, so it is back where the part is.
    CHECK_THAT((result->get_offset() - part->get_offset()).norm(), Catch::Matchers::WithinAbs(0., 1e-5));
}

struct UnmovedCase
{
    // How far the result is below the first part, and where the other part is in Z.
    double lowered;
    double other_center_z;
};

TEST_CASE("A part that does not reach below the parts it was made of is not moved", "[MeshBoolean][Model]") {
    const UnmovedCase unmoved = GENERATE(
        // 2 microns below the first part, but the other part, z -5..5, is lower still
        UnmovedCase{0.002, 0.},
        // below by less than the rounding of the vertices
        UnmovedCase{1e-5, 15.},
        // above
        UnmovedCase{-0.002, 15.});
    CAPTURE(unmoved.lowered, unmoved.other_center_z);

    Model        model;
    ModelObject *object = model.add_object();
    object->add_instance();
    const ModelVolume *part   = add_box_part(*object, Vec3d(20., 20., 20.), Vec3d(10., 10., 10.));
    const ModelVolume *other  = add_box_part(*object, Vec3d(10., 10., 10.), Vec3d(10., 10., unmoved.other_center_z));
    ModelVolume       *result = add_box_part(*object, Vec3d(20., 20., 20.), part->get_offset() - Vec3d(0., 0., unmoved.lowered));
    const Vec3d        offset = result->get_offset();

    object->raise_volume_to_bottom_of(*result, {part, other});

    CHECK_THAT((result->get_offset() - offset).norm(), Catch::Matchers::WithinAbs(0., 1e-12));
}
