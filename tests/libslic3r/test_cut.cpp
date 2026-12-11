#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/catch_approx.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <math.h>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/CutUtils.hpp"
#include "libslic3r/libslic3r.h"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/enum_bitmask.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"

using namespace Slic3r;

namespace {

// A 25 mm cube split into two 12.5 mm wide halves that butt together on the plane x = 0,
// so a groove cut at the origin crosses both of them.
struct TwoPartBox
{
    ModelObject* object = nullptr;
    ModelVolume* part_a = nullptr;
    ModelVolume* part_b = nullptr;
};

ModelVolume* add_half(ModelObject* object, float min_x)
{
    TriangleMesh cube = make_cube(12.5, 25., 25.);
    cube.translate(min_x + 6.25f, -12.5f, -12.5f);
    return object->add_volume(std::move(cube));
}

TwoPartBox add_two_part_box(Model& model)
{
    TwoPartBox box;
    box.object = model.add_object();
    box.part_a = add_half(box.object, -12.5f);
    box.part_b = add_half(box.object, 0.f);
    box.object->add_instance();
    return box;
}

ModelObject* add_single_part_box(Model& model)
{
    ModelObject* object = model.add_object();
    TriangleMesh cube = make_cube(25., 25., 25.);
    cube.translate(-12.5f, -12.5f, -12.5f);
    object->add_volume(std::move(cube));
    object->add_instance();
    return object;
}

std::vector<const ModelVolume*> model_parts(const ModelObject& object)
{
    std::vector<const ModelVolume*> parts;
    for (const ModelVolume* volume : object.volumes)
        if (volume->is_model_part() && !volume->is_cut_connector())
            parts.push_back(volume);
    return parts;
}

// Runs the dovetail cut the cut gizmo runs, with the groove at the origin.
const ModelObjectPtrs& run_dovetail(Cut& cut)
{
    Cut::Groove groove;
    groove.depth           = 3.f;
    groove.width           = 2.f;
    groove.flaps_angle     = 0.5235988f; // 30 degrees
    groove.angle           = 0.0872665f; // 5 degrees
    groove.depth_tolerance = 0.1f;
    groove.width_tolerance = 0.1f;
    return cut.perform_with_groove(groove, Transform3d::Identity(), 1, 0.f, 0.f);
}

// Painting is remapped by surface overlap, so facets touching the joint would paint the neighbour as
// well: paint the outer face of the part, away from x = 0.
void paint_away_from_joint(ModelVolume* volume)
{
    const indexed_triangle_set& its   = volume->mesh().its;
    float                       min_x = std::numeric_limits<float>::max();
    for (const Vec3f& vertex : its.vertices)
        min_x = std::min(min_x, vertex.x());

    const auto on_outer_face = [min_x](const Vec3f& vertex) { return vertex.x() < min_x + 0.01f; };

    TriangleSelector selector(volume->mesh());
    int              painted = 0;
    for (size_t i = 0; i < its.indices.size(); ++i) {
        const auto& facet = its.indices[i];
        if (on_outer_face(its.vertices[facet(0)]) && on_outer_face(its.vertices[facet(1)]) && on_outer_face(its.vertices[facet(2)])) {
            selector.set_facet(int(i), EnforcerBlockerType::Extruder2);
            ++painted;
        }
    }
    REQUIRE(painted > 0);
    REQUIRE(volume->mmu_segmentation_facets.set(selector));
}

// Area, area-weighted centroid, and farthest distance from `center` of painted facets in world space.
struct PaintStats
{
    double area     = 0.;
    Vec3d  centroid = Vec3d::Zero();
    double max_dist = 0.;
};

void add_paint_stats(PaintStats& stats, const indexed_triangle_set& its, const Transform3d& trafo, const Vec3d& center)
{
    for (const auto& facet : its.indices) {
        const Vec3d a = trafo * its.vertices[facet(0)].cast<double>();
        const Vec3d b = trafo * its.vertices[facet(1)].cast<double>();
        const Vec3d c = trafo * its.vertices[facet(2)].cast<double>();
        const double area = 0.5 * (b - a).cross(c - a).norm();
        stats.area += area;
        stats.centroid += area * (a + b + c) / 3.;
        for (const Vec3d& p : { a, b, c })
            stats.max_dist = std::max(stats.max_dist, (p - center).norm());
    }
}

} // namespace

TEST_CASE("A plane cut preserves each instance's rotation relative to the selected copy", "[Cut]")
{
    const bool keep_as_parts = GENERATE(true, false);
    const bool mirror = GENERATE(false, true);
    const double headings[] = {0., 0.5, -2.};
    const size_t selected = 1;
    const Transform3d shared = Geometry::rotation_transform({0.3, 0.2, 0.}) *
                               Geometry::scale_transform(Vec3d(mirror ? -2. : 2., 1., 1.));

    Model model;
    ModelObject* object = model.add_object();
    TriangleMesh box = make_cube(40., 20., 20.);
    box.translate(-20.f, -10.f, -10.f);
    object->add_volume(std::move(box));
    for (double heading : headings) {
        Transform3d pose = Geometry::rotation_transform({0., 0., heading}) * shared;
        pose.translation() = Vec3d(100. * object->instances.size(), 50., 20.);
        object->add_instance()->set_transformation(Geometry::Transformation(pose));
    }

    using A = ModelObjectCutAttribute;
    const ModelObjectCutAttributes placement = keep_as_parts ? ModelObjectCutAttributes(A::KeepAsParts) : A::FlipUpper | A::PlaceOnCutLower;
    Cut cut(object, selected, Geometry::rotation_transform({0.2, 0., 0.}), A::KeepUpper | A::KeepLower | placement);
    const ModelObjectPtrs& results = cut.perform_with_plane();

    REQUIRE(results.size() == (keep_as_parts ? 1 : 2));
    for (const ModelObject* result : results) {
        REQUIRE(result->instances.size() == object->instances.size());
        const Transform3d& selected_pose = result->instances[selected]->get_matrix();
        for (size_t i = 0; i < result->instances.size(); ++i) {
            const Transform3d relative = Geometry::rotation_transform({0., 0., headings[i] - headings[selected]});
            const Transform3d& pose = result->instances[i]->get_matrix();
            CHECK(pose.linear().isApprox(relative.linear() * selected_pose.linear()));
            CHECK(pose.translation().isApprox(object->instances[i]->get_offset()));
        }
    }
}

TEST_CASE("A cut keeps a brush stroke in place on a mirrored object", "[Cut]")
{
    const bool mirrored = GENERATE(false, true);
    CAPTURE(mirrored);
    Model        model;
    ModelObject* object = add_single_part_box(model);
    ModelVolume* part   = object->volumes.front();
    if (mirrored)
        object->instances.front()->set_transformation(Geometry::Transformation(Geometry::scale_transform(Vec3d(-1., 1., 1.))));

    // A brush stroke of radius 3 mm off the middle of the top face, which splits its two facets finely.
    const indexed_triangle_set& its = part->mesh().its;
    float top = std::numeric_limits<float>::lowest();
    for (const Vec3f& vertex : its.vertices)
        top = std::max(top, vertex.z());
    const Vec3f center(5.f, 7.f, top);
    int         top_facet = -1;
    for (int i = 0; i < int(its.indices.size()) && top_facet < 0; ++i) {
        const Vec3f a = its.vertices[its.indices[i](0)], b = its.vertices[its.indices[i](1)], c = its.vertices[its.indices[i](2)];
        const auto  side = [&center](const Vec3f& p, const Vec3f& q) {
            return (q.x() - p.x()) * (center.y() - p.y()) - (q.y() - p.y()) * (center.x() - p.x());
        };
        const float s0 = side(a, b), s1 = side(b, c), s2 = side(c, a);
        const bool  inside = (s0 >= 0 && s1 >= 0 && s2 >= 0) || (s0 <= 0 && s1 <= 0 && s2 <= 0);
        if (a.z() == top && b.z() == top && c.z() == top && inside)
            top_facet = i;
    }
    REQUIRE(top_facet >= 0);
    const float      radius = 3.f;
    TriangleSelector selector(part->mesh());
    selector.select_patch(top_facet,
                          std::make_unique<TriangleSelector::Sphere>(center, center + Vec3f::UnitZ(), radius, Transform3d::Identity(),
                                                                     TriangleSelector::ClippingPlane()),
                          EnforcerBlockerType::Extruder2, Transform3d::Identity(), true);
    REQUIRE(part->mmu_segmentation_facets.set(selector));

    const Transform3d to_world     = object->instances.front()->get_matrix() * part->get_matrix();
    const Vec3d       world_center = to_world * center.cast<double>();
    PaintStats        expected;
    add_paint_stats(expected, selector.get_facets(EnforcerBlockerType::Extruder2), to_world, world_center);
    REQUIRE(expected.area > 0.);
    expected.centroid /= expected.area;

    // Cut through the middle, below the stroke.
    Cut cut(object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower | ModelObjectCutAttribute::KeepPaint);
    const ModelObjectPtrs& objects = cut.perform_with_plane();
    REQUIRE(objects.size() == 2);
    PaintStats kept;
    for (const ModelObject* piece : objects)
        for (const ModelVolume* piece_part : model_parts(*piece))
            add_paint_stats(kept, piece_part->mmu_segmentation_facets.get_facets(*piece_part, EnforcerBlockerType::Extruder2),
                            piece->instances.front()->get_matrix() * piece_part->get_matrix(), world_center);
    REQUIRE(kept.area > 0.);
    kept.centroid /= kept.area;

    CAPTURE(expected.area, kept.area, expected.centroid, kept.centroid, kept.max_dist);
    CHECK(std::abs(kept.area - expected.area) < 0.15 * expected.area);
    CHECK((kept.centroid - expected.centroid).norm() < 0.1 * radius);
    CHECK(kept.max_dist < 1.2 * radius);
}

TEST_CASE("A dovetail cut keeps each part's filament", "[Cut]")
{
    Model            model;
    const TwoPartBox box = add_two_part_box(model);
    box.part_b->config.set("extruder", 2);

    Cut cut(box.object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = run_dovetail(cut);

    REQUIRE(objects.size() == 2);
    for (const ModelObject* object : objects) {
        std::vector<int>         filaments;
        std::vector<std::string> names;
        for (const ModelVolume* part : model_parts(*object)) {
            filaments.push_back(part->extruder_id());
            names.push_back(part->name);
        }
        std::sort(filaments.begin(), filaments.end());
        std::sort(names.begin(), names.end());
        REQUIRE(filaments == std::vector<int>{ 1, 2 });
        REQUIRE(names == std::vector<std::string>{ object->name, object->name + "_2" });
    }
}

TEST_CASE("A dovetail cut of a single-part object still leaves one part", "[Cut]")
{
    Model        model;
    ModelObject* object = add_single_part_box(model);

    Cut cut(object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = run_dovetail(cut);

    REQUIRE(objects.size() == 2);
    for (const ModelObject* result : objects) {
        const std::vector<const ModelVolume*> parts = model_parts(*result);
        REQUIRE(parts.size() == 1);
        REQUIRE(parts.front()->name == result->name);
    }
}

TEST_CASE("A part that restates the object's filament merges with a part that leaves it implicit", "[Cut]")
{
    Model            model;
    const TwoPartBox box = add_two_part_box(model);
    box.object->config.set("extruder", 1);
    box.part_b->config.set("extruder", 1);

    Cut cut(box.object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = run_dovetail(cut);

    REQUIRE(objects.size() == 2);
    for (const ModelObject* object : objects)
        REQUIRE(model_parts(*object).size() == 1);
}

TEST_CASE("A part that restates the object's infill merges with a part that leaves it implicit", "[Cut]")
{
    Model            model;
    const TwoPartBox box = add_two_part_box(model);
    box.object->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(50.));
    box.part_b->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(50.));

    Cut cut(box.object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = run_dovetail(cut);

    REQUIRE(objects.size() == 2);
    for (const ModelObject* object : objects)
        REQUIRE(model_parts(*object).size() == 1);
}

TEST_CASE("A dovetail cut keeps the filament of a single-part object", "[Cut]")
{
    Model        model;
    ModelObject* object = add_single_part_box(model);
    object->volumes.front()->config.set("extruder", 2);

    Cut cut(object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = run_dovetail(cut);

    REQUIRE(objects.size() == 2);
    for (const ModelObject* result : objects) {
        const std::vector<const ModelVolume*> parts = model_parts(*result);
        REQUIRE(parts.size() == 1);
        REQUIRE(parts.front()->extruder_id() == 2);
    }
}

TEST_CASE("A dovetail cut keeps modifier volumes", "[Cut]")
{
    Model            model;
    const TwoPartBox box = add_two_part_box(model);
    box.part_b->config.set("extruder", 2);

    TriangleMesh cube = make_cube(5., 5., 5.);
    cube.translate(-2.5f, -2.5f, -2.5f);
    ModelVolume* modifier = box.object->add_volume(std::move(cube));
    modifier->set_type(ModelVolumeType::PARAMETER_MODIFIER);

    Cut cut(box.object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = run_dovetail(cut);

    REQUIRE(objects.size() == 2);
    for (const ModelObject* object : objects) {
        std::vector<int> filaments;
        size_t           others = 0;
        for (const ModelVolume* volume : object->volumes) {
            if (volume->is_model_part() && !volume->is_cut_connector())
                filaments.push_back(volume->extruder_id());
            else
                ++others;
        }
        std::sort(filaments.begin(), filaments.end());
        REQUIRE(filaments == std::vector<int>{ 1, 2 });
        REQUIRE(others == 1);
    }
}

TEST_CASE("A dovetail cut keeps per-part process settings", "[Cut]")
{
    Model            model;
    const TwoPartBox box = add_two_part_box(model);
    box.part_b->config.set_key_value("sparse_infill_density", new ConfigOptionPercent(50.));

    Cut cut(box.object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = run_dovetail(cut);

    REQUIRE(objects.size() == 2);
    for (const ModelObject* object : objects) {
        const std::vector<const ModelVolume*> parts = model_parts(*object);
        REQUIRE(parts.size() == 2);
        std::vector<std::string> densities;
        for (const ModelVolume* part : parts)
            if (part->config.has("sparse_infill_density"))
                densities.push_back(part->config.opt_serialize("sparse_infill_density"));
        REQUIRE(densities.size() == 1);
        REQUIRE(densities.front() == "50%");
    }
}

TEST_CASE("Paint stays on its own part after a dovetail cut", "[Cut]")
{
    Model            model;
    const TwoPartBox box = add_two_part_box(model);
    paint_away_from_joint(box.part_a);
    box.part_b->config.set("extruder", 2);

    Cut cut(box.object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower | ModelObjectCutAttribute::KeepPaint);
    const ModelObjectPtrs& objects = run_dovetail(cut);

    REQUIRE(objects.size() == 2);
    for (const ModelObject* object : objects) {
        const std::vector<const ModelVolume*> parts = model_parts(*object);
        REQUIRE(parts.size() == 2);
        std::vector<int> painted_filaments;
        for (const ModelVolume* part : parts)
            if (part->mmu_segmentation_facets.has_facets(*part, EnforcerBlockerType::Extruder2))
                painted_filaments.push_back(part->extruder_id());
        REQUIRE(painted_filaments.size() == 1);
        REQUIRE(painted_filaments.front() == 1);
    }
}

TEST_CASE("A dovetail cut keeps parts with different materials apart", "[Cut]")
{
    Model            model;
    const TwoPartBox box = add_two_part_box(model);
    box.part_a->set_material_id("mat_a");
    box.part_b->set_material_id("mat_b");

    Cut cut(box.object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = run_dovetail(cut);

    REQUIRE(objects.size() == 2);
    for (const ModelObject* object : objects) {
        std::vector<std::string> materials;
        for (const ModelVolume* part : model_parts(*object)) {
            REQUIRE(part->extruder_id() == 1);
            materials.push_back(part->material_id());
        }
        std::sort(materials.begin(), materials.end());
        REQUIRE(materials == std::vector<std::string>{ "mat_a", "mat_b" });
    }
}

TEST_CASE("A dovetail cut inherits the object's filament", "[Cut]")
{
    Model            model;
    const TwoPartBox box = add_two_part_box(model);
    box.object->config.set("extruder", 3);

    Cut cut(box.object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = run_dovetail(cut);

    REQUIRE(objects.size() == 2);
    for (const ModelObject* object : objects) {
        const std::vector<const ModelVolume*> parts = model_parts(*object);
        REQUIRE(parts.size() == 1);
        REQUIRE(parts.front()->extruder_id() == 3);
    }
}

TEST_CASE("Cut by contour keeps each part's filament", "[Cut]")
{
    Model        model;
    ModelObject* object = model.add_object();
    add_half(object, -12.5f);
    ModelVolume* right = add_half(object, 0.f);
    right->config.set("extruder", 2);
    object->add_instance();

    Cut cut(object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects =
        cut.perform_by_contour(object, { { true, false }, { true, false } }, 0);

    REQUIRE(objects.size() == 1);
    std::vector<int> filaments;
    for (const ModelVolume* part : model_parts(*objects.front()))
        filaments.push_back(part->extruder_id());
    std::sort(filaments.begin(), filaments.end());
    REQUIRE(filaments == std::vector<int>{ 1, 2 });
}

const ModelObjectPtrs& run_concentric(Cut& cut, double radius)
{
    ConcentricCutParams params;
    params.radius = radius;
    return cut.perform_with_concentric(params);
}

double max_local_radius(const ModelVolume& volume, const Transform3d& cut_matrix)
{
    const Geometry::Transformation transformation(cut_matrix);
    const Transform3d     inverse = transformation.get_rotation_matrix().inverse() *
                                   Geometry::translation_transform(-1. * transformation.get_offset());
    double result = 0.;
    for (const Vec3f& vertex : volume.mesh().its.vertices) {
        const Vec3d p = inverse * (volume.get_matrix() * vertex.cast<double>());
        result = std::max(result, std::sqrt(p.x() * p.x() + p.y() * p.y()));
    }
    return result;
}

TEST_CASE("A concentric cut conserves volume and closes both pieces", "[Cut]")
{
    Model        model;
    ModelObject* object = add_single_part_box(model);
    const double original = its_volume(object->volumes.front()->mesh().its);

    Cut cut(object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& pieces = run_concentric(cut, 5.);
    REQUIRE(pieces.size() == 2);

    const TriangleMesh& inner = pieces[0]->volumes.front()->mesh();
    const TriangleMesh& outer = pieces[1]->volumes.front()->mesh();
    REQUIRE(its_num_open_edges(inner.its) == 0);
    REQUIRE(its_num_open_edges(outer.its) == 0);
    REQUIRE(its_volume(inner.its) == Catch::Approx(M_PI * 25. * 25.).epsilon(0.01));
    REQUIRE(its_volume(inner.its) + its_volume(outer.its) == Catch::Approx(original).epsilon(0.001));
    REQUIRE(max_local_radius(*pieces[0]->volumes.front(), Transform3d::Identity()) <= 5.05);
}

TEST_CASE("A concentric cut follows the cut plane normal as its axis", "[Cut]")
{
    Model        model;
    ModelObject* object = add_single_part_box(model);
    const double original = its_volume(object->volumes.front()->mesh().its);

    const Transform3d matrix = Geometry::translation_transform(Vec3d(1., 2., 0.)) *
                               Geometry::rotation_transform(0.5 * PI * Vec3d::UnitX());
    Cut cut(object, 0, matrix,
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& pieces = run_concentric(cut, 4.);
    REQUIRE(pieces.size() == 2);
    REQUIRE(max_local_radius(*pieces[0]->volumes.front(), matrix) <= 4.05);
    REQUIRE(its_volume(pieces[0]->volumes.front()->mesh().its) +
            its_volume(pieces[1]->volumes.front()->mesh().its) == Catch::Approx(original).epsilon(0.001));
}

TEST_CASE("A concentric cut uses the plane center as a point on the axis", "[Cut]")
{
    Model        model;
    ModelObject* object = add_single_part_box(model);
    const Transform3d matrix = Geometry::translation_transform(Vec3d(5., 0., 0.));

    Cut cut(object, 0, matrix,
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& pieces = run_concentric(cut, 5.);
    REQUIRE(pieces.size() == 2);

    const ModelVolume* vol = pieces[0]->volumes.front();
    const BoundingBoxf3 bb = vol->mesh().transformed_bounding_box(vol->get_matrix());
    REQUIRE(bb.min.x() >= -0.05);
    REQUIRE(bb.max.x() <= 10.05);
    REQUIRE(bb.center().x() == Catch::Approx(5.).margin(0.2));
}

TEST_CASE("A concentric cut with degenerate radii does not produce two pieces", "[Cut]")
{
    const double radius = GENERATE(0., 100.);
    CAPTURE(radius);

    Model        model;
    ModelObject* object = add_single_part_box(model);
    const double original = its_volume(object->volumes.front()->mesh().its);

    Cut cut(object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& pieces = run_concentric(cut, radius);

    if (radius == 0.) {
        REQUIRE(pieces.empty());
    } else {
        REQUIRE(pieces.size() == 1);
        REQUIRE(its_volume(pieces[0]->volumes.front()->mesh().its) == Catch::Approx(original).epsilon(0.001));
    }
}

TEST_CASE("A concentric cut can keep both pieces as parts of one object", "[Cut]")
{
    Model        model;
    ModelObject* object = add_single_part_box(model);
    const double original = its_volume(object->volumes.front()->mesh().its);

    Cut cut(object, 0, Transform3d::Identity(),
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower |
            ModelObjectCutAttribute::KeepAsParts);
    const ModelObjectPtrs& pieces = run_concentric(cut, 5.);
    REQUIRE(pieces.size() == 1);
    REQUIRE(pieces[0]->volumes.size() == 2);

    double total = 0.;
    for (const ModelVolume* volume : pieces[0]->volumes)
        total += its_volume(volume->mesh().its);
    REQUIRE(total == Catch::Approx(original).epsilon(0.001));
}
