#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/CutBounded.hpp"
#include "libslic3r/CutUtils.hpp"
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


// ---- Bounded ("Limit cut area") cuts ------------------------------------------------------------------------------

namespace {

constexpr double CELL = 5.; // mm

struct Cell { int x, y, z; };

// A watertight mesh made of unit cells: only the faces between a filled and an empty cell are kept, and they share
// lattice vertices, so any shape whose cells touch by whole faces closes into one manifold shell per piece.
TriangleMesh voxel_mesh(const std::vector<Cell>& cells)
{
    auto filled = [&cells](int x, int y, int z) {
        return std::any_of(cells.begin(), cells.end(), [x, y, z](const Cell& c) { return c.x == x && c.y == y && c.z == z; });
    };
    indexed_triangle_set its;
    std::vector<std::pair<Vec3i32, int>> index;
    auto vertex = [&](int x, int y, int z) {
        const Vec3i32 key(x, y, z);
        for (const auto& [k, i] : index)
            if (k == key)
                return i;
        its.vertices.emplace_back(float(x * CELL), float(y * CELL), float(z * CELL));
        index.emplace_back(key, int(its.vertices.size()) - 1);
        return int(its.vertices.size()) - 1;
    };
    auto quad = [&](std::array<Vec3i32, 4> q) {
        int i[4];
        for (int k = 0; k < 4; ++k)
            i[k] = vertex(q[k].x(), q[k].y(), q[k].z());
        its.indices.emplace_back(i[0], i[1], i[2]);
        its.indices.emplace_back(i[0], i[2], i[3]);
    };
    for (const Cell& c : cells) {
        const int x = c.x, y = c.y, z = c.z;
        if (!filled(x + 1, y, z)) quad({ Vec3i32(x + 1, y, z), Vec3i32(x + 1, y + 1, z), Vec3i32(x + 1, y + 1, z + 1), Vec3i32(x + 1, y, z + 1) });
        if (!filled(x - 1, y, z)) quad({ Vec3i32(x, y, z), Vec3i32(x, y, z + 1), Vec3i32(x, y + 1, z + 1), Vec3i32(x, y + 1, z) });
        if (!filled(x, y + 1, z)) quad({ Vec3i32(x, y + 1, z), Vec3i32(x, y + 1, z + 1), Vec3i32(x + 1, y + 1, z + 1), Vec3i32(x + 1, y + 1, z) });
        if (!filled(x, y - 1, z)) quad({ Vec3i32(x, y, z), Vec3i32(x + 1, y, z), Vec3i32(x + 1, y, z + 1), Vec3i32(x, y, z + 1) });
        if (!filled(x, y, z + 1)) quad({ Vec3i32(x, y, z + 1), Vec3i32(x + 1, y, z + 1), Vec3i32(x + 1, y + 1, z + 1), Vec3i32(x, y + 1, z + 1) });
        if (!filled(x, y, z - 1)) quad({ Vec3i32(x, y, z), Vec3i32(x, y + 1, z), Vec3i32(x + 1, y + 1, z), Vec3i32(x + 1, y, z) });
    }
    return TriangleMesh(its);
}

void add_box(std::vector<Cell>& cells, int x0, int x1, int y0, int y1, int z0, int z1)
{
    for (int x = x0; x <= x1; ++x)
        for (int y = y0; y <= y1; ++y)
            for (int z = z0; z <= z1; ++z)
                cells.push_back({ x, y, z });
}

ModelObject* add_voxel_object(Model& model, const std::vector<Cell>& cells)
{
    ModelObject* object = model.add_object();
    object->add_volume(voxel_mesh(cells));
    object->add_instance();
    return object;
}

// A horizontal cut plane at height z (mm).
Transform3d plane_at(double z) { return Geometry::translation_transform(Vec3d(0., 0., z)); }

CutRect rect_mm(double x0, double y0, double x1, double y1) { return CutRect{ Vec2d(x0, y0), Vec2d(x1, y1) }; }

struct BoundedRun
{
    Model          split_model;
    ModelObject*   split = nullptr;
    BoundedCutPlan plan;
};

void plan_run(BoundedRun& run, const ModelObject& object, const Transform3d& cut_matrix, const CutRect& rect)
{
    run.split = make_bounded_split_object(run.split_model, object, 0, cut_matrix);
    REQUIRE(run.split != nullptr);
    run.plan = plan_bounded_cut(*run.split, 0, cut_matrix, rect);
}

const ModelObjectPtrs& cut_bounded(Cut& cut, const ModelObject& object, const BoundedRun& run, int dowels = 0)
{
    return cut.perform_by_contour(&object, run.plan.parts, dowels, &run.plan);
}

// Every model part of an object merged into one mesh, in object coordinates.
indexed_triangle_set solid_of(const ModelObject& object)
{
    indexed_triangle_set its;
    for (const ModelVolume* v : model_parts(object)) {
        TriangleMesh m = v->mesh();
        m.transform(v->get_matrix());
        its_merge(its, m.its);
    }
    return its;
}

size_t count_inside(const BoundedCutPlan& plan, CapClass cls)
{
    return size_t(std::count_if(plan.contours.begin(), plan.contours.end(), [cls](const BoundedCutPlan::Contour& c) { return c.cls == cls; }));
}

} // namespace

TEST_CASE("Bounded cut of two cubes cuts only the one inside the area", "[Cut][Bounded]")
{
    Model        model;
    std::vector<Cell> cells;
    add_box(cells, 0, 2, 0, 2, 0, 2); // cube A, 15 mm
    add_box(cells, 5, 7, 0, 2, 0, 2); // cube B
    ModelObject* object = add_voxel_object(model, cells);

    const Transform3d cut_matrix = plane_at(7.5);
    BoundedRun        run;
    plan_run(run, *object, cut_matrix, rect_mm(-1., -1., 16., 16.));

    REQUIRE(run.plan.contours.size() == 2);
    CHECK(count_inside(run.plan, CapClass::Inside) == 1);
    CHECK(count_inside(run.plan, CapClass::Outside) == 1);
    CHECK_FALSE(run.plan.has_straddling);
    CHECK(run.plan.separates);
    REQUIRE(run.plan.weld_groups.size() == 1);
    CHECK(run.plan.weld_groups.front().size() == 2);

    Cut cut(run.split, 0, cut_matrix, ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = cut_bounded(cut, *object, run);
    CHECK(cut.weld_fallbacks() == 0);

    REQUIRE(objects.size() == 2);
    size_t shells = 0;
    for (const ModelObject* o : objects) {
        const indexed_triangle_set its = solid_of(*o);
        CHECK(its_num_open_edges(its) == 0);
        shells += its_number_of_patches(its);
    }
    CHECK(shells == 3);
}

TEST_CASE("Bounded cut of a U through one leg leaves the other leg attached", "[Cut][Bounded]")
{
    Model             model;
    std::vector<Cell> cells;
    add_box(cells, 0, 6, 0, 0, 0, 1); // base
    add_box(cells, 0, 0, 0, 0, 2, 5); // left leg
    add_box(cells, 6, 6, 0, 0, 2, 5); // right leg
    ModelObject* object = add_voxel_object(model, cells);

    const Transform3d cut_matrix = plane_at(17.5);
    BoundedRun        run;
    plan_run(run, *object, cut_matrix, rect_mm(-1., -1., 6., 6.));
    REQUIRE(run.plan.separates);

    Cut cut(run.split, 0, cut_matrix, ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = cut_bounded(cut, *object, run);
    CHECK(cut.weld_fallbacks() == 0);
    REQUIRE(objects.size() == 2);

    // The upper object is the top of the left leg alone, the lower one the rest of the U in one piece.
    const indexed_triangle_set upper = solid_of(*objects[0]);
    const indexed_triangle_set lower = solid_of(*objects[1]);
    CHECK(its_num_open_edges(upper) == 0);
    CHECK(its_number_of_patches(upper) == 1);
    CHECK(its_num_open_edges(lower) == 0);
    CHECK(its_number_of_patches(lower) == 1);
    CHECK(std::abs(its_volume(upper)) < std::abs(its_volume(lower)));
    CHECK(std::abs(std::abs(its_volume(upper)) - 2.5 * CELL * CELL * CELL) < 1e-2);
}

TEST_CASE("Bounded cut through a row of mesh vertices still welds the shells outside the area", "[Cut][Bounded]")
{
    // The plane runs exactly along the voxel grid, so every cut face is bounded by existing mesh edges, and the cap
    // triangulation can leave zero area faces along a straight run of edge vertices.
    Model             model;
    std::vector<Cell> cells;
    add_box(cells, 0, 6, 0, 3, 0, 1); // base
    add_box(cells, 0, 0, 0, 3, 2, 5); // left leg
    add_box(cells, 6, 6, 0, 3, 2, 5); // right leg
    ModelObject* object = add_voxel_object(model, cells);

    const Transform3d cut_matrix = plane_at(4. * CELL);
    BoundedRun        run;
    plan_run(run, *object, cut_matrix, rect_mm(-1., -1., 6., 21.));
    REQUIRE(run.plan.separates);

    Cut cut(run.split, 0, cut_matrix, ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = cut_bounded(cut, *object, run);
    CHECK(cut.weld_fallbacks() == 0);
    REQUIRE(objects.size() == 2);

    const indexed_triangle_set upper = solid_of(*objects[0]);
    const indexed_triangle_set lower = solid_of(*objects[1]);
    CHECK(its_num_open_edges(upper) == 0);
    CHECK(its_number_of_patches(upper) == 1);
    CHECK(its_num_open_edges(lower) == 0);
    CHECK(its_number_of_patches(lower) == 1);
    CHECK(std::abs(std::abs(its_volume(upper)) - 8. * CELL * CELL * CELL) < 1e-2);
}

TEST_CASE("Bounded cut through mesh vertices of an object placed on the bed still welds", "[Cut][Bounded]")
{
    // As loaded in the app: the mesh is centred on its volume origin and the instance sits off the world origin,
    // so the vertices on the plane are only on it to within float rounding.
    Model             model;
    std::vector<Cell> cells;
    add_box(cells, 0, 6, 0, 3, 0, 1); // base
    add_box(cells, 0, 0, 0, 3, 2, 5); // left leg
    add_box(cells, 6, 6, 0, 3, 2, 5); // right leg
    ModelObject* object = add_voxel_object(model, cells);
    object->center_around_origin();
    const Vec3d at(128.37, 91.13, 15.);
    object->instances.front()->set_offset(at);

    // The plane goes through the bounding box centre, as the gizmo places it, at the height of a row of vertices.
    // As in GLGizmoCut3D::get_cut_matrix(), the cut matrix is taken relative to the instance offset.
    const BoundingBoxf3 bb         = object->instance_bounding_box(0);
    const Vec3d         center     = Vec3d(bb.center().x(), bb.center().y(), bb.min.z() + 4. * CELL);
    const Transform3d   cut_matrix = Geometry::translation_transform(center - object->instances.front()->get_offset());
    const double        half_x     = 0.5 * bb.size().x();
    BoundedRun          run;
    plan_run(run, *object, cut_matrix, rect_mm(-half_x - 1.5, -20., -half_x + CELL + 1.5, 20.));
    REQUIRE(run.plan.separates);

    Cut cut(run.split, 0, cut_matrix, ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = cut_bounded(cut, *object, run);
    CHECK(cut.weld_fallbacks() == 0);
    REQUIRE(objects.size() == 2);

    const indexed_triangle_set upper = solid_of(*objects[0]);
    const indexed_triangle_set lower = solid_of(*objects[1]);
    CHECK(its_num_open_edges(upper) == 0);
    CHECK(its_number_of_patches(upper) == 1);
    CHECK(its_num_open_edges(lower) == 0);
    CHECK(its_number_of_patches(lower) == 1);
    CHECK(std::abs(std::abs(its_volume(upper)) - 8. * CELL * CELL * CELL) < 1e-2);
}

TEST_CASE("Bounded cut weld drops the zero area faces a cap fan leaves along a straight edge", "[Cut][Bounded]")
{
    // A 20 mm square cut through a row of vertices, its walls split every 5 mm, each cap closed by a fan from the
    // middle of a side, as the cap triangulation can do: the fan's first and last faces have no area. The two caps
    // fan out from different sides, so those faces do not pair up across the weld.
    auto half_box = [](bool upper) {
        std::vector<Cell> cells;
        add_box(cells, 0, 3, 0, 3, upper ? 0 : -2, upper ? 1 : -1);
        indexed_triangle_set its = voxel_mesh(cells).its;
        its.indices.erase(std::remove_if(its.indices.begin(), its.indices.end(),
                                         [&its](const stl_triangle_vertex_indices& f) {
                                             return its.vertices[f[0]].z() == 0.f && its.vertices[f[1]].z() == 0.f &&
                                                    its.vertices[f[2]].z() == 0.f;
                                         }),
                          its.indices.end());
        // The outline at z = 0, counterclockwise seen from above, starting in the middle of the side y = 0.
        std::vector<Vec2f> outline;
        for (int x = 2; x < 4; ++x) outline.emplace_back(x * CELL, 0.f);
        for (int y = 0; y < 4; ++y) outline.emplace_back(4 * CELL, y * CELL);
        for (int x = 4; x > 0; --x) outline.emplace_back(x * CELL, 4 * CELL);
        for (int y = 4; y > 0; --y) outline.emplace_back(0.f, y * CELL);
        for (int x = 0; x < 2; ++x) outline.emplace_back(x * CELL, 0.f);
        if (!upper)
            std::rotate(outline.begin(), outline.begin() + 4, outline.end()); // from the middle of the side x = 20
        std::vector<int> loop;
        for (const Vec2f& p : outline) {
            const auto it = std::find(its.vertices.begin(), its.vertices.end(), Vec3f(p.x(), p.y(), 0.f));
            REQUIRE(it != its.vertices.end());
            loop.push_back(int(it - its.vertices.begin()));
        }
        // The upper box is closed from below, so its cap faces down; the lower one's faces up.
        for (size_t i = 1; i + 1 < loop.size(); ++i)
            its.indices.emplace_back(loop[0], upper ? loop[i + 1] : loop[i], upper ? loop[i] : loop[i + 1]);
        its_compactify_vertices(its);
        return its;
    };

    Model        model;
    ModelObject* object = model.add_object();
    object->add_volume(TriangleMesh(half_box(true)));
    object->add_volume(TriangleMesh(half_box(false)));
    object->add_instance();
    for (const ModelVolume* v : object->volumes)
        REQUIRE(its_num_open_edges(v->mesh().its) == 0);

    // The cut area is away from the face, so the two halves are rejoined.
    const Transform3d    cut_matrix = Transform3d::Identity();
    const BoundedCutPlan plan       = plan_bounded_cut(*object, 0, cut_matrix, rect_mm(100., 100., 110., 110.));
    REQUIRE(plan.contours.size() == 1);
    CHECK(plan.contours.front().cls == CapClass::Outside);
    REQUIRE(plan.weld_groups.size() == 1);

    CHECK(weld_rejoined_shells(*object, plan, 0, cut_matrix) == 0);
    const indexed_triangle_set& welded = object->volumes[plan.weld_groups.front().front()]->mesh().its;
    CHECK(its_num_open_edges(welded) == 0);
    CHECK(its_number_of_patches(welded) == 1);
    CHECK(std::abs(std::abs(its_volume(welded)) - 8000.) < 1e-2);
}

TEST_CASE("Bounded cut of a ring at one of its two crossings does not separate it", "[Cut][Bounded]")
{
    Model             model;
    std::vector<Cell> cells;
    for (int x = 0; x <= 4; ++x)
        for (int z = 0; z <= 4; ++z)
            if (x == 0 || x == 4 || z == 0 || z == 4)
                cells.push_back({ x, 0, z });
    ModelObject* object = add_voxel_object(model, cells);

    BoundedRun run;
    plan_run(run, *object, plane_at(12.5), rect_mm(-1., -1., 6., 6.));
    CHECK(count_inside(run.plan, CapClass::Inside) == 1);
    CHECK(count_inside(run.plan, CapClass::Outside) == 1);
    CHECK_FALSE(run.plan.separates);
}

TEST_CASE("Bounded cut classifies a tube face inside the area as Inside", "[Cut][Bounded]")
{
    Model             model;
    std::vector<Cell> cells;
    for (int x = 0; x <= 2; ++x)
        for (int y = 0; y <= 2; ++y)
            if (x != 1 || y != 1)
                add_box(cells, x, x, y, y, 0, 3);
    ModelObject* object = add_voxel_object(model, cells);

    BoundedRun run;
    plan_run(run, *object, plane_at(7.5), rect_mm(-1., -1., 16., 16.));
    REQUIRE(run.plan.contours.size() == 1);
    CHECK(run.plan.contours.front().cls == CapClass::Inside);
    CHECK(run.plan.contours.front().shape.holes.size() == 1);
    CHECK(run.plan.separates);
}

TEST_CASE("Bounded cut with the area's edge across a cut face is refused", "[Cut][Bounded]")
{
    Model             model;
    std::vector<Cell> cells;
    add_box(cells, 0, 2, 0, 2, 0, 2);
    ModelObject* object = add_voxel_object(model, cells);

    BoundedRun run;
    plan_run(run, *object, plane_at(7.5), rect_mm(-1., -1., 7., 16.));
    CHECK(run.plan.has_straddling);
    CHECK(count_inside(run.plan, CapClass::Straddling) == 1);
}

// True when the point lies inside the closed mesh: counts crossings of a ray along +x, nudged off the voxel lattice.
static bool point_in_solid(const indexed_triangle_set& its, const Vec3d& point)
{
    const Vec3d p = point + Vec3d(0., 0.0123, 0.0071);
    size_t      crossings = 0;
    for (const stl_triangle_vertex_indices& f : its.indices) {
        const Vec3d a = its.vertices[f[0]].cast<double>(), b = its.vertices[f[1]].cast<double>(), c = its.vertices[f[2]].cast<double>();
        // Solve p + t * x = a + u * (b - a) + v * (c - a) in the y-z plane.
        const Vec2d e1 = (b - a).tail<2>(), e2 = (c - a).tail<2>(), d = (p - a).tail<2>();
        const double det = e1.x() * e2.y() - e1.y() * e2.x();
        if (std::abs(det) < 1e-12)
            continue;
        const double u = (d.x() * e2.y() - d.y() * e2.x()) / det;
        const double v = (e1.x() * d.y() - e1.y() * d.x()) / det;
        if (u < 0. || v < 0. || u + v > 1.)
            continue;
        const double x = a.x() + u * (b.x() - a.x()) + v * (c.x() - a.x());
        if (x > p.x())
            ++crossings;
    }
    return crossings % 2 == 1;
}

TEST_CASE("Bounded cut puts a plug on a flipped face into the pieces that hold material", "[Cut][Bounded]")
{
    // Base with a left leg (L), a right post (R) carrying a bar that ends in a hook hanging down at x = 2.
    // The plane cuts L, R and the hook. The area covers L and the hook but not R, so R stays whole and joins the
    // base to the bar. One of the faces at L and at the hook then has its lower side going to the upper object.
    Model             model;
    std::vector<Cell> cells;
    add_box(cells, 0, 5, 0, 0, 0, 0); // base
    add_box(cells, 0, 0, 0, 0, 1, 3); // L
    add_box(cells, 5, 5, 0, 0, 1, 5); // R
    add_box(cells, 2, 4, 0, 0, 5, 5); // bar
    add_box(cells, 2, 2, 0, 0, 2, 4); // hook, clear of the base
    ModelObject* object = add_voxel_object(model, cells);

    const double      plane_z    = 12.5;
    const Transform3d cut_matrix = plane_at(plane_z);
    BoundedRun        run;
    plan_run(run, *object, cut_matrix, rect_mm(-1., -1., 16., 6.));
    REQUIRE(run.plan.separates);
    REQUIRE(run.plan.any_flipped());

    const Vec2d at_l(2.5, 2.5), at_hook(12.5, 2.5);
    const int   l_face    = run.plan.inside_contour_at(at_l);
    const int   hook_face = run.plan.inside_contour_at(at_hook);
    REQUIRE(l_face >= 0);
    REQUIRE(hook_face >= 0);
    // Exactly one of the two faces is flipped: they sit on opposite sides of the joined base and bar.
    REQUIRE(run.plan.contour_flipped[size_t(l_face)] != run.plan.contour_flipped[size_t(hook_face)]);
    const Vec2d at = run.plan.contour_flipped[size_t(l_face)] ? at_l : at_hook;

    // A plug on the flipped face, placed as the gizmo places it: shifted half its height above the plane.
    const float  depth     = 3.f;
    ModelVolume* connector = run.split->add_volume(TriangleMesh(its_make_cylinder(1., 1.)), ModelVolumeType::NEGATIVE_VOLUME);
    connector->set_transformation(Geometry::translation_transform(Vec3d(at.x(), at.y(), plane_z + 0.5 * depth)) *
                                  Geometry::scale_transform(Vec3d(2., 2., double(depth))));
    connector->cut_info = { CutConnectorType::Plug, 0.f, 0.1f };

    Cut cut(run.split, 0, cut_matrix, ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower);
    const ModelObjectPtrs& objects = cut_bounded(cut, *object, run);
    REQUIRE(objects.size() == 2);

    // The object holding the material just above the face takes the hole, the one holding the material just below
    // it takes the peg, whichever of them is called upper.
    for (const ModelObject* o : objects) {
        const indexed_triangle_set solid      = solid_of(*o);
        const bool                 holds_above = point_in_solid(solid, Vec3d(at.x(), at.y(), plane_z + 1.));
        const bool                 holds_below = point_in_solid(solid, Vec3d(at.x(), at.y(), plane_z - 1.));
        REQUIRE(holds_above != holds_below);
        size_t holes = 0, pegs = 0;
        for (const ModelVolume* v : o->volumes)
            if (v->is_cut_connector())
                (v->is_negative_volume() ? holes : pegs) += 1;
        INFO("object " << o->name << " holds material above the face " << holds_above);
        CHECK(holes == (holds_above ? 1u : 0u));
        CHECK(pegs == (holds_above ? 0u : 1u));
    }
}

TEST_CASE("Bounded cut with an area larger than the cross-section matches the plane cut", "[Cut][Bounded]")
{
    Model             model;
    std::vector<Cell> cells;
    add_box(cells, 0, 2, 0, 1, 0, 3);
    ModelObject*      object     = add_voxel_object(model, cells);
    const Transform3d cut_matrix = Geometry::translation_transform(Vec3d(7., 5., 9.)) * Geometry::rotation_transform(Vec3d(0.3, 0.2, 0.));

    BoundedRun run;
    plan_run(run, *object, cut_matrix, rect_mm(-100., -100., 100., 100.));
    REQUIRE(run.plan.separates);
    CHECK(run.plan.weld_groups.empty());

    const ModelObjectCutAttributes keep_both = ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower;
    Cut                    bounded(run.split, 0, cut_matrix, keep_both);
    const ModelObjectPtrs& a = cut_bounded(bounded, *object, run);
    Cut                    plain(object, 0, cut_matrix, keep_both);
    const ModelObjectPtrs& b = plain.perform_with_plane();

    REQUIRE(a.size() == 2);
    REQUIRE(b.size() == 2);
    for (size_t i = 0; i < 2; ++i) {
        const indexed_triangle_set sa = solid_of(*a[i]);
        const indexed_triangle_set sb = solid_of(*b[i]);
        CHECK(sa.indices.size() == sb.indices.size());
        CHECK(std::abs(its_volume(sa) - its_volume(sb)) < 1e-3);
        const BoundingBoxf3 ba = a[i]->instance_bounding_box(0);
        const BoundingBoxf3 bb = b[i]->instance_bounding_box(0);
        CHECK((ba.min - bb.min).norm() < 1e-3);
        CHECK((ba.max - bb.max).norm() < 1e-3);
    }
}

TEST_CASE("Bounded cut keeps paint next to a welded seam", "[Cut][Bounded]")
{
    Model             model;
    std::vector<Cell> cells;
    add_box(cells, 0, 2, 0, 2, 0, 2); // A, cut
    add_box(cells, 5, 7, 0, 2, 0, 2); // B, rejoined
    ModelObject* object = add_voxel_object(model, cells);
    ModelVolume* volume = object->volumes.front();

    // Paint B's front face (y = 0), which crosses the plane and so lies on the welded seam.
    const indexed_triangle_set& its = volume->mesh().its;
    const Transform3d           to_object = volume->get_matrix();
    TriangleSelector            selector(volume->mesh());
    for (size_t i = 0; i < its.indices.size(); ++i) {
        bool on_face = true;
        for (int k = 0; k < 3; ++k) {
            const Vec3d p = to_object * its.vertices[its.indices[i](k)].cast<double>();
            on_face &= std::abs(p.y()) < 1e-3 && p.x() > 5. * CELL - 1e-3;
        }
        if (on_face)
            selector.set_facet(int(i), EnforcerBlockerType::Extruder2);
    }
    REQUIRE(volume->mmu_segmentation_facets.set(selector));

    const Transform3d cut_matrix = plane_at(7.5);
    BoundedRun        run;
    plan_run(run, *object, cut_matrix, rect_mm(-1., -1., 16., 16.));
    REQUIRE(run.plan.separates);

    Cut cut(run.split, 0, cut_matrix,
            ModelObjectCutAttribute::KeepUpper | ModelObjectCutAttribute::KeepLower | ModelObjectCutAttribute::KeepPaint);
    const ModelObjectPtrs& objects = cut_bounded(cut, *object, run);
    REQUIRE(objects.size() == 2);

    PaintStats painted;
    for (const ModelObject* o : objects)
        for (const ModelVolume* part : model_parts(*o))
            add_paint_stats(painted, part->mmu_segmentation_facets.get_facets(*part, EnforcerBlockerType::Extruder2),
                            o->instances.front()->get_matrix() * part->get_matrix(), Vec3d::Zero());
    const double face_area = 3. * CELL * 3. * CELL;
    CHECK(std::abs(painted.area - face_area) < 0.01 * face_area);
    // The paint stays on B: its centre is the centre of B's front face.
    const Vec3d centre = painted.centroid / painted.area;
    CHECK(std::abs(centre.x() - 6.5 * CELL) < 0.5);
    CHECK(std::abs(centre.y()) < 0.5);
}

TEST_CASE("Bounded cut follows a side chosen by hand and keeps joined shells together", "[Cut][Bounded]")
{
    Model             model;
    std::vector<Cell> cells;
    add_box(cells, 0, 2, 0, 2, 0, 2); // cube A, cut
    add_box(cells, 5, 7, 0, 2, 0, 2); // cube B, outside the area, so joined again
    ModelObject* object = add_voxel_object(model, cells);

    const Transform3d cut_matrix = plane_at(7.5);
    BoundedRun        run;
    plan_run(run, *object, cut_matrix, rect_mm(-1., -1., 16., 16.));
    REQUIRE(run.plan.separates);
    REQUIRE(run.plan.weld_groups.size() == 1);
    const std::vector<size_t> group = run.plan.weld_groups.front();
    REQUIRE(group.size() == 2);

    // Moving one shell of the joined group moves the whole group.
    std::vector<bool> upper;
    for (const Cut::Part& p : run.plan.parts)
        upper.push_back(p.selected);
    upper[group.back()] = !upper[group.back()];
    run.plan.set_selection(upper);
    CHECK(run.plan.parts[group.front()].selected == run.plan.parts[group.back()].selected);
    CHECK(run.plan.separates);

    // Putting both halves of the cut cube on one side leaves nothing cut.
    size_t inside = run.plan.contours.size();
    for (size_t i = 0; i < run.plan.contours.size(); ++i)
        if (run.plan.contours[i].cls == CapClass::Inside)
            inside = i;
    REQUIRE(inside < run.plan.contours.size());
    const BoundedCutPlan::Contour& face = run.plan.contours[inside];
    REQUIRE(!face.above.empty());
    REQUIRE(!face.below.empty());
    upper.clear();
    for (const Cut::Part& p : run.plan.parts)
        upper.push_back(p.selected);
    for (size_t b : face.below)
        upper[b] = upper[face.above.front()];
    run.plan.set_selection(upper);
    CHECK_FALSE(run.plan.separates);

    // The face is found by a point inside it, whatever its class.
    CHECK(run.plan.contour_at(Vec2d(7.5, 7.5)) == int(inside));
    CHECK(run.plan.contour_at(Vec2d(200., 200.)) == -1);
}
