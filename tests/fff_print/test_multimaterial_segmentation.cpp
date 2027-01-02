#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/MultiMaterialSegmentation.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/libslic3r.h"

#include "test_helpers.hpp"

using namespace Slic3r;

namespace {

// Builds a closed box [0, sx] x [0, sy] x [0, sz] whose side faces are split horizontally at z_split
// so the lower and upper halves can be painted independently.
TriangleMesh make_z_split_box(float sx, float sy, float sz, float z_split)
{
    indexed_triangle_set its;
    // 3 rings of 4 vertices: z = 0, z = z_split, z = sz
    const float zs[3] = {0.f, z_split, sz};
    for (int k = 0; k < 3; ++k) {
        its.vertices.emplace_back(0.f, 0.f, zs[k]);
        its.vertices.emplace_back(sx,  0.f, zs[k]);
        its.vertices.emplace_back(sx,  sy,  zs[k]);
        its.vertices.emplace_back(0.f, sy,  zs[k]);
    }
    // Bottom face (z = 0, normal -Z)
    its.indices.emplace_back(0, 2, 1);
    its.indices.emplace_back(0, 3, 2);
    // Top face (z = sz, normal +Z)
    its.indices.emplace_back(8, 9, 10);
    its.indices.emplace_back(8, 10, 11);
    // Side walls for lower band (k=0) and upper band (k=1)
    for (int band = 0; band < 2; ++band) {
        const int b = band * 4;
        const int t = (band + 1) * 4;
        for (int e = 0; e < 4; ++e) {
            const int en = (e + 1) % 4;
            its.indices.emplace_back(b + e, b + en, t + en);
            its.indices.emplace_back(b + e, t + en, t + e);
        }
    }
    return TriangleMesh(std::move(its));
}

double layer_filament_area_mm2(const PrintObject &object, size_t layer_idx, int filament_id)
{
    double area = 0.;
    for (const LayerRegion *region : object.get_layer(int(layer_idx))->regions())
        if (region->region().config().outer_wall_filament_id.value == filament_id)
            for (const Surface &s : region->slices.surfaces)
                area += s.area();
    return area * SCALING_FACTOR * SCALING_FACTOR;
}

double layer_filament_x_span_mm(const PrintObject &object, size_t layer_idx, int filament_id)
{
    BoundingBox bb;
    for (const LayerRegion *region : object.get_layer(int(layer_idx))->regions())
        if (region->region().config().outer_wall_filament_id.value == filament_id && !region->slices.empty())
            bb.merge(get_extents(region->slices.surfaces));
    return bb.defined ? unscale<double>(bb.size().x()) : 0.;
}

// Paints the top face of `volume` with filament 2 and its bottom face with filament 3.
void paint_top_and_bottom(ModelVolume &volume)
{
    const TriangleMesh  &mesh = volume.mesh();
    const BoundingBoxf3  bbox = mesh.bounding_box();
    TriangleSelector     selector(mesh);
    for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
        bool top = true, bottom = true;
        for (int j = 0; j < 3; ++j) {
            const double z = mesh.its.vertices[mesh.its.indices[i][j]].z();
            top    = top && std::abs(z - bbox.max.z()) < EPSILON;
            bottom = bottom && std::abs(z - bbox.min.z()) < EPSILON;
        }
        if (top)
            selector.set_facet(i, EnforcerBlockerType::Extruder2);
        else if (bottom)
            selector.set_facet(i, EnforcerBlockerType::Extruder3);
    }
    REQUIRE(volume.mmu_segmentation_facets.set(selector));
}

// Paints the +X side faces of `volume` with filament 2.
void paint_max_x_side(ModelVolume &volume)
{
    const TriangleMesh &mesh  = volume.mesh();
    const double        max_x = mesh.bounding_box().max.x();
    TriangleSelector    selector(mesh);
    for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
        bool on_side = true;
        for (int j = 0; j < 3; ++j)
            on_side = on_side && std::abs(mesh.its.vertices[mesh.its.indices[i][j]].x() - max_x) < EPSILON;
        if (on_side)
            selector.set_facet(i, EnforcerBlockerType::Extruder2);
    }
    REQUIRE(volume.mmu_segmentation_facets.set(selector));
}

size_t layers_with_filament(const PrintObject &object, int filament_id)
{
    size_t count = 0;
    for (const Layer *layer : object.layers())
        for (const LayerRegion *region : layer->regions())
            if (region->region().config().outer_wall_filament_id.value == filament_id && !region->slices.empty()) {
                ++count;
                break;
            }
    return count;
}

} // namespace

TEST_CASE("Painted top and bottom surfaces color their paint penetration layers", "[MultiMaterialSegmentation]")
{
    // 0 follows the shell layers; other values apply as set, below or above the shell.
    const auto [top_penetration, bottom_penetration, expected_top, expected_bottom] =
        GENERATE(table<int, int, size_t, size_t>({{0, 0, 5, 4}, {2, 3, 2, 3}, {7, 6, 7, 6}}));
    CAPTURE(top_penetration, bottom_penetration);

    // A 4 mm cube at 0.2 mm layers has 20 layers, enough to keep the top and bottom bands apart.
    DynamicPrintConfig config = Test::multifilament_config(3, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"top_shell_layers", "5"},
        {"bottom_shell_layers", "4"},
        {"top_color_penetration_layers", std::to_string(top_penetration)},
        {"bottom_color_penetration_layers", std::to_string(bottom_penetration)},
        {"gcode_comments", "1"}, // Match init_print so the second apply changes only the model.
    });

    Print print;
    Model model;
    Test::init_print({TriangleMesh(its_make_cube(20, 20, 4))}, print, model, config);
    paint_top_and_bottom(*model.objects.front()->volumes.front());
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 20);

    CHECK(layers_with_filament(object, 2) == expected_top);
    CHECK(layers_with_filament(object, 3) == expected_bottom);
}

TEST_CASE("Painted top and bottom surfaces keep the full shell behind the paint penetration layers", "[MultiMaterialSegmentation]")
{
    const std::string ensure      = GENERATE("none", "ensure_critical_only", "ensure_moderate", "ensure_all");
    const int         penetration = GENERATE(0, 1, 3);
    CAPTURE(ensure, penetration);

    // A 4 mm cube at 0.2 mm layers has 20 layers: 4 bottom shell layers, 11 sparse ones and 5 top shell layers.
    const size_t       top_shell = 5, bottom_shell = 4;
    DynamicPrintConfig config = Test::multifilament_config(3, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"wall_loops", "2"},
        {"top_shell_layers", std::to_string(top_shell)},
        {"top_shell_thickness", "0"},
        {"bottom_shell_layers", std::to_string(bottom_shell)},
        {"bottom_shell_thickness", "0"},
        {"sparse_infill_density", "15%"},
        {"ensure_vertical_shell_thickness", ensure},
        {"interface_shells", "0"},
        {"top_color_penetration_layers", std::to_string(penetration)},
        {"bottom_color_penetration_layers", std::to_string(penetration)},
        {"gcode_comments", "1"}, // Match init_print so the second apply changes only the model.
    });

    Print print;
    Model model;
    Test::init_print({TriangleMesh(its_make_cube(20, 20, 4))}, print, model, config);
    paint_top_and_bottom(*model.objects.front()->volumes.front());
    print.apply(model, config);
    print.process();

    REQUIRE(print.objects().size() == 1);
    const PrintObject &object = *print.objects().front();
    REQUIRE(object.layers().size() == 20);

    for (size_t i = 0; i < object.layers().size(); ++i) {
        double sparse = 0.;
        for (const LayerRegion *region : object.get_layer(int(i))->regions())
            for (const Surface &surface : region->fill_surfaces.surfaces)
                if (surface.surface_type == stInternal)
                    sparse += unscale<double>(unscale<double>(surface.area()));
        CAPTURE(i, sparse);
        if (i < bottom_shell || i >= object.layers().size() - top_shell)
            CHECK(sparse < 1.); // mm2, of the 400 mm2 layer
        else
            CHECK(sparse > 200.);
    }
}

TEST_CASE("The maximum width of a segmented region limits how deep side paint reaches into the model", "[MultiMaterialSegmentation]")
{
    // 0 lets the paint meet the rest of the layer halfway across the 20 mm wide cube.
    const auto [penetration, expected_depth] = GENERATE(table<double, double>({{0., 10.}, {2., 2.}, {5., 5.}}));
    CAPTURE(penetration);

    // A 4 mm cube at 0.2 mm layers has 20 layers; the 11th is away from the top and bottom shells.
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"mmu_segmented_region_max_width", std::to_string(penetration)},
        {"gcode_comments", "1"}, // Match init_print so the second apply changes only the model.
    });

    Print print;
    Model model;
    Test::init_print({TriangleMesh(its_make_cube(20, 20, 4))}, print, model, config);
    paint_max_x_side(*model.objects.front()->volumes.front());
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 20);

    BoundingBox painted;
    for (const LayerRegion *region : object.get_layer(10)->regions())
        if (region->region().config().outer_wall_filament_id.value == 2 && !region->slices.empty())
            painted.merge(get_extents(region->slices.surfaces));
    REQUIRE(painted.defined);
    CHECK_THAT(unscale<double>(painted.size().x()), Catch::Matchers::WithinAbs(expected_depth, 0.1));
}

TEST_CASE("Paint depth percentage limits side paint penetration with a minimum wall line floor", "[MultiMaterialSegmentation]")
{
    {
        const PrintConfigDef &def = print_config_def;
        const ConfigOptionDef *depth_def  = def.get("mmu_segmented_region_depth_percent");
        const ConfigOptionDef *walls_def  = def.get("mmu_segmented_region_min_walls");
        const ConfigOptionDef *smooth_def = def.get("mmu_segmented_region_smooth_transition");
        REQUIRE(depth_def != nullptr);
        REQUIRE(walls_def != nullptr);
        REQUIRE(smooth_def != nullptr);
        CHECK(depth_def->mode == comSimple);
        CHECK(walls_def->mode == comSimple);
        CHECK(smooth_def->mode == comSimple);
        CHECK(depth_def->get_default_value<ConfigOptionPercent>()->value == 100.);
        CHECK(walls_def->get_default_value<ConfigOptionInt>()->value == 2);
        CHECK(smooth_def->get_default_value<ConfigOptionBool>()->value == true);
    }

    // A 20x20x4 mm cube has an inscribed half-width of 10 mm and 20 layers at 0.2 mm layer height.
    // With 0.4 mm nozzle (outer wall 0.42 mm, inner wall 0.45 mm), 2 wall lines ≈ 0.82 mm and 6 wall lines ≈ 2.45 mm.
    const auto [depth_percent, min_walls, expected_min_mm, expected_max_mm] =
        GENERATE(table<int, int, double, double>({
            {100, 6, 9.85, 10.15}, // Default 100% reaches center
            {50,  6, 4.85,  5.15}, // 50% of 10 mm = 5 mm
            {0,   6, 2.25,  2.65}, // 0% floors at 6 wall lines (3 closed loops)
            {0,   2, 0.70,  0.98}, // 0% floors at 2 wall lines (1 closed loop)
            {0,   5, 2.25,  2.65}, // Odd value normalizes upward to even 6
        }));
    CAPTURE(depth_percent, min_walls);

    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"mmu_segmented_region_depth_percent", std::to_string(depth_percent)},
        {"mmu_segmented_region_min_walls", std::to_string(min_walls)},
        {"mmu_segmented_region_smooth_transition", "0"},
        {"gcode_comments", "1"},
    });

    Print print;
    Model model;
    Test::init_print({TriangleMesh(its_make_cube(20, 20, 4))}, print, model, config);
    paint_max_x_side(*model.objects.front()->volumes.front());
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 20);

    const double span_x = layer_filament_x_span_mm(object, 10, 2);
    CHECK(span_x >= expected_min_mm);
    CHECK(span_x <= expected_max_mm);
}

TEST_CASE("Paint depth percentage overrides legacy maximum width when set below 100%", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"mmu_segmented_region_max_width", "8"},
        {"mmu_segmented_region_depth_percent", "30"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "0"},
        {"gcode_comments", "1"},
    });

    Print print;
    Model model;
    Test::init_print({TriangleMesh(its_make_cube(20, 20, 4))}, print, model, config);
    paint_max_x_side(*model.objects.front()->volumes.front());
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 20);

    // 30% of 10 mm = 3.0 mm (not the legacy 8.0 mm).
    CHECK_THAT(layer_filament_x_span_mm(object, 10, 2), Catch::Matchers::WithinAbs(3.0, 0.15));
}

TEST_CASE("Fully painted layers omit hidden base core without smoothing and taper smoothly to zero with dome smoothing", "[MultiMaterialSegmentation]")
{
    // 20x20x16 mm box split at z = 8 mm (80 layers at 0.2 mm):
    // lower half (z < 8 mm) has all 4 side faces painted with filament 2;
    // upper half (z > 8 mm) has only the +X side face painted with filament 2.
    const bool smooth = GENERATE(false, true);
    CAPTURE(smooth);

    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "20"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", smooth ? "1" : "0"},
        {"gcode_comments", "1"},
    });

    Print print;
    Model model;
    Test::init_print({make_z_split_box(20.f, 20.f, 16.f, 8.f)}, print, model, config);
    ModelVolume &volume = *model.objects.front()->volumes.front();
    const TriangleMesh &mesh = volume.mesh();
    const BoundingBoxf3 bbox = mesh.bounding_box();
    const double        z_mid = 0.5 * (bbox.min.z() + bbox.max.z());
    const double        max_x = bbox.max.x();
    TriangleSelector selector(mesh);
    for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
        double min_z = 1e9, max_z = -1e9;
        bool on_max_x = true;
        for (int j = 0; j < 3; ++j) {
            const Vec3f &v = mesh.its.vertices[mesh.its.indices[i][j]];
            min_z    = std::min(min_z, double(v.z()));
            max_z    = std::max(max_z, double(v.z()));
            on_max_x = on_max_x && std::abs(double(v.x()) - max_x) < EPSILON;
        }
        if (max_z - min_z < EPSILON)
            continue; // Skip horizontal top/bottom caps.
        if (max_z <= z_mid + EPSILON)
            selector.set_facet(i, EnforcerBlockerType::Extruder2); // Lower half: 100% side-painted.
        else if (on_max_x)
            selector.set_facet(i, EnforcerBlockerType::Extruder2); // Upper half: partially painted.
    }
    REQUIRE(volume.mmu_segmentation_facets.set(selector));
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 80);

    // Upper half (partially painted) retains a large base-filament interior and ~2 mm painted band.
    CHECK(layer_filament_area_mm2(object, 60, 1) > 300.0);
    CHECK_THAT(layer_filament_x_span_mm(object, 60, 2), Catch::Matchers::WithinAbs(2.0, 0.2));

    if (!smooth) {
        // Without smoothing, every fully painted lower layer has zero hidden base filament.
        CHECK(layer_filament_area_mm2(object, 38, 1) == 0.0);
        CHECK(layer_filament_area_mm2(object, 20, 1) == 0.0);
        CHECK(layer_filament_area_mm2(object, 5,  1) == 0.0);
    } else {
        // With variable-slope dome smoothing, layers right below z = 8 mm keep a tapering base core
        // that shrinks progressively until it disappears deeper inside the fully painted region.
        const double area_near = layer_filament_area_mm2(object, 38, 1);
        const double area_mid  = layer_filament_area_mm2(object, 30, 1);
        const double area_deep = layer_filament_area_mm2(object, 5,  1);
        CHECK(area_near > 100.0);
        CHECK(area_mid > 0.0);
        CHECK(area_mid < area_near);
        CHECK(area_deep == 0.0);
    }
}

TEST_CASE("Smooth paint depth transition ramps side paint depth gradually at a painted band edge", "[MultiMaterialSegmentation]")
{
    // 20x20x12 mm box split at z = 6 mm (60 layers at 0.2 mm):
    // lower half unpainted, upper half +X side painted at 60% depth (6.0 mm), min walls 2 (~0.82 mm).
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "60"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "1"},
        {"gcode_comments", "1"},
    });

    Print print;
    Model model;
    Test::init_print({make_z_split_box(20.f, 20.f, 12.f, 6.f)}, print, model, config);
    ModelVolume &volume = *model.objects.front()->volumes.front();
    const TriangleMesh &mesh = volume.mesh();
    const BoundingBoxf3 bbox = mesh.bounding_box();
    const double        z_mid = 0.5 * (bbox.min.z() + bbox.max.z());
    const double        max_x = bbox.max.x();
    TriangleSelector selector(mesh);
    for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
        double min_z = 1e9, max_z = -1e9;
        bool on_max_x = true;
        for (int j = 0; j < 3; ++j) {
            const Vec3f &v = mesh.its.vertices[mesh.its.indices[i][j]];
            min_z    = std::min(min_z, double(v.z()));
            max_z    = std::max(max_z, double(v.z()));
            on_max_x = on_max_x && std::abs(double(v.x()) - max_x) < EPSILON;
        }
        if (max_z - min_z > EPSILON && min_z >= z_mid - EPSILON && on_max_x)
            selector.set_facet(i, EnforcerBlockerType::Extruder2);
    }
    REQUIRE(volume.mmu_segmentation_facets.set(selector));
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 60);

    const double span_edge = layer_filament_x_span_mm(object, 31, 2);
    const double span_mid  = layer_filament_x_span_mm(object, 37, 2);
    const double span_far  = layer_filament_x_span_mm(object, 50, 2);
    CHECK(span_edge >= 0.7);
    CHECK(span_edge < 2.0);
    CHECK(span_mid > span_edge);
    CHECK(span_mid < span_far);
    CHECK_THAT(span_far, Catch::Matchers::WithinAbs(6.0, 0.2));
}

TEST_CASE("Vertically adjacent painted colors smooth independently to d_min at their seam while preserving zero-base fully painted stacks", "[MultiMaterialSegmentation]")
{
    // Part A: 20x20x16 mm box split at z = 8 mm (80 layers at 0.2 mm).
    // +X side: lower half (z <= 8) painted Extruder3, upper half (z >= 8) painted Extruder2; other sides unpainted base (Extruder1).
    // At 60% depth (6.0 mm) and min 6 walls (~2.45 mm), both Extruder3 and Extruder2 must taper smoothly to d_min at z = 8 mm
    // with the base filament wedging right between them up to d_min.
    {
        DynamicPrintConfig config = Test::multifilament_config(3, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "60"},
            {"mmu_segmented_region_min_walls", "6"},
            {"mmu_segmented_region_smooth_transition", "1"},
            {"gcode_comments", "1"},
        });

        Print print;
        Model model;
        Test::init_print({make_z_split_box(20.f, 20.f, 16.f, 8.f)}, print, model, config);
        ModelVolume &volume = *model.objects.front()->volumes.front();
        const TriangleMesh &mesh  = volume.mesh();
        const BoundingBoxf3 bbox  = mesh.bounding_box();
        const double        z_mid = 0.5 * (bbox.min.z() + bbox.max.z());
        const double        max_x = bbox.max.x();
        TriangleSelector    selector(mesh);
        for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
            double min_z = 1e9, max_z = -1e9;
            bool   on_max_x = true;
            for (int j = 0; j < 3; ++j) {
                const Vec3f &v = mesh.its.vertices[mesh.its.indices[i][j]];
                min_z    = std::min(min_z, double(v.z()));
                max_z    = std::max(max_z, double(v.z()));
                on_max_x = on_max_x && std::abs(double(v.x()) - max_x) < EPSILON;
            }
            if (max_z - min_z < EPSILON || !on_max_x)
                continue;
            selector.set_facet(i, (max_z <= z_mid + EPSILON) ? EnforcerBlockerType::Extruder3 : EnforcerBlockerType::Extruder2);
        }
        REQUIRE(volume.mmu_segmentation_facets.set(selector));
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 80);

        // Lower band (Extruder 3): full 6.0 mm far from seam, ramps down to d_min (~2.45 mm) right below z = 8 mm.
        const double g_far  = layer_filament_x_span_mm(object, 15, 3);
        const double g_mid  = layer_filament_x_span_mm(object, 35, 3);
        const double g_seam = layer_filament_x_span_mm(object, 39, 3);
        CHECK_THAT(g_far, Catch::Matchers::WithinAbs(6.0, 0.25));
        CHECK(g_seam >= 2.25);
        CHECK(g_seam <= 2.85);
        CHECK(g_mid > g_seam);
        CHECK(g_mid < g_far);

        // Upper band (Extruder 2): ramps up from d_min (~2.45 mm) right above z = 8 mm to full 6.0 mm far from seam.
        const double y_seam = layer_filament_x_span_mm(object, 40, 2);
        const double y_mid  = layer_filament_x_span_mm(object, 44, 2);
        const double y_far  = layer_filament_x_span_mm(object, 65, 2);
        CHECK(y_seam >= 2.25);
        CHECK(y_seam <= 2.85);
        CHECK(y_mid > y_seam);
        CHECK(y_mid < y_far);
        CHECK_THAT(y_far, Catch::Matchers::WithinAbs(6.0, 0.25));

        // Base filament wedges behind both colors at the seam (strictly more base area at seam than deep inside either band).
        CHECK(layer_filament_area_mm2(object, 39, 1) > layer_filament_area_mm2(object, 15, 1) + 25.0);
        CHECK(layer_filament_area_mm2(object, 40, 1) > layer_filament_area_mm2(object, 65, 1) + 25.0);
    }

    // Part B: Purely 2-color fully painted stack (all 4 sides painted Extruder3 below z = 8, Extruder2 above z = 8,
    // no base filament anywhere). Smoothing must NOT inject phantom base filament at the seam.
    {
        DynamicPrintConfig config = Test::multifilament_config(3, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "40"},
            {"mmu_segmented_region_min_walls", "6"},
            {"mmu_segmented_region_smooth_transition", "1"},
            {"gcode_comments", "1"},
        });

        Print print;
        Model model;
        Test::init_print({make_z_split_box(20.f, 20.f, 16.f, 8.f)}, print, model, config);
        ModelVolume &volume = *model.objects.front()->volumes.front();
        const TriangleMesh &mesh  = volume.mesh();
        const BoundingBoxf3 bbox  = mesh.bounding_box();
        const double        z_mid = 0.5 * (bbox.min.z() + bbox.max.z());
        TriangleSelector    selector(mesh);
        for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
            double min_z = 1e9, max_z = -1e9;
            for (int j = 0; j < 3; ++j) {
                const Vec3f &v = mesh.its.vertices[mesh.its.indices[i][j]];
                min_z = std::min(min_z, double(v.z()));
                max_z = std::max(max_z, double(v.z()));
            }
            if (max_z - min_z < EPSILON)
                continue;
            selector.set_facet(i, (max_z <= z_mid + EPSILON) ? EnforcerBlockerType::Extruder3 : EnforcerBlockerType::Extruder2);
        }
        REQUIRE(volume.mmu_segmentation_facets.set(selector));
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 80);

        CHECK(layer_filament_area_mm2(object, 15, 1) == 0.0);
        CHECK(layer_filament_area_mm2(object, 39, 1) == 0.0);
        CHECK(layer_filament_area_mm2(object, 40, 1) == 0.0);
        CHECK(layer_filament_area_mm2(object, 65, 1) == 0.0);
    }
}

TEST_CASE("Smooth paint depth transition clips wider source core to contracted neighbor at geometry steps", "[MultiMaterialSegmentation]")
{
    // Stepped two-stage prism: lower 40x40x8 mm centered at (0,0), upper 24x24x8 mm centered at (0,0) on top (z=8..16 mm).
    // +X faces of both stages are painted Extruder 2; depth_percent = 25%, min_walls = 2 (d_min ~0.82 mm), smooth ON.
    // On the upper stage (R_max = 12 mm -> d_target = 3.0 mm), smoothing from the wider lower core must be clipped
    // to the upper safe_inner first so it ramps smoothly over ~4 layers (~0.87 mm) instead of flattening ~15 layers at d_min.
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "25"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "1"},
        {"gcode_comments", "1"},
    });

    TriangleMesh lower = make_cube(40., 40., 8.);
    lower.translate(-20.f, -20.f, 0.f);
    TriangleMesh upper = make_cube(24., 24., 8.);
    upper.translate(-12.f, -12.f, 8.f);

    Print print;
    Model model;
    ModelObject *mo = model.add_object();
    ModelVolume *v_low = mo->add_volume(lower);
    ModelVolume *v_up  = mo->add_volume(upper);

    auto paint_pos_x = [](ModelVolume &vol, double target_x) {
        const TriangleMesh &mesh = vol.mesh();
        TriangleSelector    selector(mesh);
        for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
            bool on_face = true;
            for (int j = 0; j < 3; ++j)
                on_face = on_face && std::abs(double(mesh.its.vertices[mesh.its.indices[i][j]].x()) - target_x) < EPSILON;
            if (on_face)
                selector.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(vol.mmu_segmentation_facets.set(selector));
    };
    paint_pos_x(*v_low, 20.0);
    paint_pos_x(*v_up, 12.0);

    mo->add_instance();
    mo->ensure_on_bed();
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 80);

    // Right above the step (layer 40, z=8.2 mm): starts smoothly near d_min (~0.85..1.25 mm).
    // 2 layers higher (layer 42, z=8.6 mm): already curving wider than layer 40.
    // 8 layers higher (layer 48, z=9.8 mm): already converged to full 3.0 mm (not flattened at d_min!).
    const double span_step = layer_filament_x_span_mm(object, 40, 2);
    const double span_mid  = layer_filament_x_span_mm(object, 42, 2);
    const double span_up   = layer_filament_x_span_mm(object, 48, 2);
    CHECK(span_step >= 0.70);
    CHECK(span_step <= 1.35);
    CHECK(span_mid > span_step + 0.10);
    CHECK(span_mid < span_up);
    CHECK_THAT(span_up, Catch::Matchers::WithinAbs(3.0, 0.25));
}

TEST_CASE("Paint base filament overrides interior base color for painted models and dedicated filler slots", "[MultiMaterialSegmentation]")
{
    // Metadata check: comSimple, default 0 ("Follow object").
    {
        const ConfigOptionDef *def = print_config_def.get("mmu_segmented_region_base_filament");
        REQUIRE(def != nullptr);
        CHECK(def->mode == comSimple);
        CHECK(def->default_value->getInt() == 0);
    }

    // Part A: Object default filament is Extruder 1 (e.g. dark), upper half +X painted Extruder 2 (e.g. skin),
    // lower half 100% unpainted Extruder 1. Setting mmu_segmented_region_base_filament = 2 turns Extruder 2
    // into the interior base on the upper half while dome-tapering cleanly into the unpainted lower half.
    {
        DynamicPrintConfig config = Test::multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "20"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "1"},
            {"mmu_segmented_region_base_filament", "2"},
            {"gcode_comments", "1"},
        });

        Print print;
        Model model;
        Test::init_print({make_z_split_box(20.f, 20.f, 12.f, 6.f)}, print, model, config);
        ModelVolume &volume = *model.objects.front()->volumes.front();
        const TriangleMesh &mesh  = volume.mesh();
        const BoundingBoxf3 bbox  = mesh.bounding_box();
        const double        z_mid = 0.5 * (bbox.min.z() + bbox.max.z());
        const double        max_x = bbox.max.x();
        TriangleSelector    selector(mesh);
        for (int i = 0; i < int(mesh.its.indices.size()); ++i) {
            double min_z = 1e9, max_z = -1e9;
            bool   on_max_x = true;
            for (int j = 0; j < 3; ++j) {
                const Vec3f &v = mesh.its.vertices[mesh.its.indices[i][j]];
                min_z    = std::min(min_z, double(v.z()));
                max_z    = std::max(max_z, double(v.z()));
                on_max_x = on_max_x && std::abs(double(v.x()) - max_x) < EPSILON;
            }
            if (max_z - min_z > EPSILON && min_z >= z_mid - EPSILON && on_max_x)
                selector.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(volume.mmu_segmentation_facets.set(selector));
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 60);

        const double upper_ext2 = layer_filament_area_mm2(object, 45, 2);
        const double upper_ext1 = layer_filament_area_mm2(object, 45, 1);
        const double seam_ext2  = layer_filament_area_mm2(object, 28, 2);
        const double deep_ext2  = layer_filament_area_mm2(object, 5, 2);

        // Upper half: Extruder 2 fills the interior core (~280+ mm^2); unpainted Extruder 1 shrinks to the outer ~2 mm shell.
        CHECK(upper_ext2 > 260.0);
        CHECK(upper_ext1 > 60.0);
        CHECK(upper_ext1 < 140.0);
        // Lower unpainted Extruder 1 half: Extruder 2 domes smoothly near z = 6 mm and vanishes deep inside.
        CHECK(seam_ext2 > 50.0);
        CHECK(seam_ext2 < upper_ext2);
        CHECK(deep_ext2 == 0.0);
    }

    // Part B: Dedicated internal filler slot (Extruder 3 not painted on any facet) fills interior core safely.
    {
        DynamicPrintConfig config = Test::multifilament_config(3, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "20"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "0"},
            {"mmu_segmented_region_base_filament", "3"},
            {"gcode_comments", "1"},
        });

        Print print;
        Model model;
        Test::init_print({make_cube(20., 20., 4.)}, print, model, config);
        paint_max_x_side(*model.objects.front()->volumes.front());
        print.apply(model, config);

        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 20);

        const double core_ext3 = layer_filament_area_mm2(object, 10, 3);
        const double rim_ext1  = layer_filament_area_mm2(object, 10, 1);
        const double rim_ext2  = layer_filament_area_mm2(object, 10, 2);
        CHECK(core_ext3 > 220.0);
        CHECK(rim_ext1 > 50.0);
        CHECK(rim_ext2 > 25.0);
        CHECK(rim_ext2 < 60.0);
    }
}

TEST_CASE("Smooth paint depth transition bevels below top penetration layers at a step without adding swaps under unpainted top caps", "[MultiMaterialSegmentation]")
{
    // Part A: Stepped prism (lower 20x20x6 mm, upper 10x20x4 mm on x in [0,10]) with top_shell_layers = 3 (0.6 mm).
    // Paint the max_x wall (x = 20) and the horizontal step ledge (z = 6, x in [10,20]) with Extruder 2.
    auto slice_step = [](bool smooth) {
        DynamicPrintConfig config = Test::multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "3"},
            {"top_color_penetration_layers", "3"},
            {"top_shell_thickness", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "0"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", smooth ? "1" : "0"},
            {"gcode_comments", "1"},
        });

        TriangleMesh lower = make_cube(20., 20., 8.);
        TriangleMesh upper = make_cube(10., 20., 4.);
        const auto   lbb   = lower.bounding_box();
        const auto   ubb   = upper.bounding_box();
        upper.translate(float(lbb.min.x() - ubb.min.x()), float(lbb.min.y() - ubb.min.y()), float(lbb.max.z() - ubb.min.z()));

        Print print;
        Model model;
        Test::init_print({lower}, print, model, config);
        ModelObject *mo = model.objects.front();
        ModelVolume *v_low = mo->volumes.front();
        ModelVolume *v_up  = mo->add_volume(upper);
        (void)v_up;

        const TriangleMesh &m     = v_low->mesh();
        const auto          mbb   = m.bounding_box();
        TriangleSelector selector(m);
        for (int i = 0; i < int(m.its.indices.size()); ++i) {
            bool on_max_x = true;
            bool on_top_ledge = true;
            for (int j = 0; j < 3; ++j) {
                const auto &v = m.its.vertices[m.its.indices[i][j]];
                on_max_x     = on_max_x && std::abs(double(v.x()) - mbb.max.x()) < EPSILON;
                on_top_ledge = on_top_ledge && std::abs(double(v.z()) - mbb.max.z()) < EPSILON;
            }
            if (on_max_x || on_top_ledge)
                selector.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(v_low->mmu_segmentation_facets.set(selector));

        print.apply(model, config);
        REQUIRE(print.objects().size() == 1);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 60);
        // Layer 37 = bottom of 3 top penetration layers, Layer 36 = first layer below top penetration,
        // Layer 26 = mid S-curve bevel, Layer 5 = far below bevel.
        return std::array<double, 4>{
            layer_filament_x_span_mm(object, 37, 2),
            layer_filament_x_span_mm(object, 36, 2),
            layer_filament_x_span_mm(object, 26, 2),
            layer_filament_x_span_mm(object, 5, 2)
        };
    };

    const auto off = slice_step(false);
    const auto on  = slice_step(true);
    // Top penetration layer (layer 37) stays intact in both modes (>= 9.5 mm ledge width).
    CHECK(off[0] >= 9.5);
    CHECK(on[0]  >= 9.5);
    // Right below the 3 penetration layers (layer 36): OFF snaps to thin wall (< 1.2 mm), ON departs smoothly (no cliff!).
    CHECK(off[1] < 1.2);
    CHECK(on[1]  > 8.0);
    // Mid-bevel (layer 26) narrows smoothly between full ledge and thin wall, and layer 5 returns to thin wall.
    CHECK(on[2]  < on[1]);
    CHECK(on[2]  > 2.5);
    CHECK(on[3]  < 1.2);

    // Part B: Flat top-painted cube with NO side paint below must NOT inject Extruder 2 below top penetration layers.
    {
        DynamicPrintConfig config = Test::multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "3"},
            {"top_color_penetration_layers", "3"},
            {"top_shell_thickness", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "0"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "1"},
            {"gcode_comments", "1"},
        });
        Print print;
        Model model;
        Test::init_print({make_cube(20., 20., 4.)}, print, model, config);
        ModelVolume *vol = model.objects.front()->volumes.front();
        const TriangleMesh &m = vol->mesh();
        const double max_z = m.bounding_box().max.z();
        TriangleSelector selector(m);
        for (int i = 0; i < int(m.its.indices.size()); ++i) {
            bool on_top = true;
            for (int j = 0; j < 3; ++j)
                on_top = on_top && std::abs(double(m.its.vertices[m.its.indices[i][j]].z()) - max_z) < EPSILON;
            if (on_top)
                selector.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(vol->mmu_segmentation_facets.set(selector));
        print.apply(model, config);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 20);
        CHECK(layer_filament_area_mm2(object, 17, 2) > 250.0);
        CHECK(layer_filament_area_mm2(object, 15, 2) == 0.0);
    }

    // Part C: Continuous same-color step (upper max_x wall + horizontal step ledge + lower max_x wall all painted Extruder 2):
    // (1) Upper wall right above the step (layer 40) must NOT be pinched thinner than mid-upper-stage (layer 50);
    // (2) Step top layer (layer 39) must overlap underneath the upper wall (span > 11.0 mm, not disconnected at 10.0 mm).
    {
        DynamicPrintConfig config = Test::multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "3"},
            {"top_color_penetration_layers", "3"},
            {"top_shell_thickness", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "30"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "1"},
            {"gcode_comments", "1"},
        });

        TriangleMesh lower = make_cube(20., 20., 8.);
        TriangleMesh upper = make_cube(10., 20., 4.);
        const auto   lbb   = lower.bounding_box();
        const auto   ubb   = upper.bounding_box();
        upper.translate(float(lbb.min.x() - ubb.min.x()), float(lbb.min.y() - ubb.min.y()), float(lbb.max.z() - ubb.min.z()));

        Print print;
        Model model;
        Test::init_print({lower}, print, model, config);
        ModelObject *mo    = model.objects.front();
        ModelVolume *v_low = mo->volumes.front();
        ModelVolume *v_up  = mo->add_volume(upper);

        {
            const TriangleMesh &m = v_low->mesh();
            const auto mbb = m.bounding_box();
            TriangleSelector sel(m);
            for (int i = 0; i < int(m.its.indices.size()); ++i) {
                bool on_max_x = true, on_top = true;
                for (int j = 0; j < 3; ++j) {
                    const auto &v = m.its.vertices[m.its.indices[i][j]];
                    on_max_x = on_max_x && std::abs(double(v.x()) - mbb.max.x()) < EPSILON;
                    on_top   = on_top   && std::abs(double(v.z()) - mbb.max.z()) < EPSILON;
                }
                if (on_max_x || on_top)
                    sel.set_facet(i, EnforcerBlockerType::Extruder2);
            }
            REQUIRE(v_low->mmu_segmentation_facets.set(sel));
        }
        paint_max_x_side(*v_up);

        print.apply(model, config);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 60);

        const double up_mid   = layer_filament_x_span_mm(object, 50, 2);
        const double up_step  = layer_filament_x_span_mm(object, 40, 2);
        const double step_top = layer_filament_x_span_mm(object, 39, 2);
        const double low_mid  = layer_filament_x_span_mm(object, 5, 2);
        CHECK(up_mid   > 1.35);
        CHECK(up_step  >= up_mid - 0.10); // Bug 1 guard: zero false pinching above the step.
        CHECK(step_top > 11.2);           // Bug 2 guard: overlaps under upper wall (10 mm ledge + ~1.5 mm upper wall).
        CHECK(low_mid  < 3.5);
    }
}

TEST_CASE("Local MAT paint depth preserves base core across thin necks of wide dumbbells", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "30"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "0"},
        {"gcode_comments", "1"},
    });

    // Dumbbell: two 20x20x4 mm lobes (local R = 10 mm) joined by a 14x4x4 mm neck (local r = 2 mm).
    // Global R_max * 30% = 3.0 mm would sever the 4 mm neck completely; local MAT must keep the neck core intact.
    TriangleMesh left_lobe  = make_cube(20., 20., 4.);
    left_lobe.translate(-25.f, -10.f, 0.f);
    TriangleMesh neck       = make_cube(14., 4., 4.);
    neck.translate(-7.f, -2.f, 0.f);
    TriangleMesh right_lobe = make_cube(20., 20., 4.);
    right_lobe.translate(5.f, -10.f, 0.f);

    Print print;
    Model model;
    Test::init_print({left_lobe}, print, model, config);
    ModelObject *mo      = model.objects.front();
    ModelVolume *v_neck  = mo->add_volume(neck);
    ModelVolume *v_right = mo->add_volume(right_lobe);

    // Paint both +/-Y sides of the thin neck and the +X side of the right lobe with Extruder 2,
    // leaving the left lobe unpainted (Extruder 1) so the merged island exposes base filament on the surface.
    {
        const TriangleMesh &m   = v_neck->mesh();
        const auto          mbb = m.bounding_box();
        TriangleSelector    sel(m);
        for (int i = 0; i < int(m.its.indices.size()); ++i) {
            bool on_min_y = true, on_max_y = true;
            for (int j = 0; j < 3; ++j) {
                const auto &v = m.its.vertices[m.its.indices[i][j]];
                on_min_y = on_min_y && std::abs(double(v.y()) - mbb.min.y()) < EPSILON;
                on_max_y = on_max_y && std::abs(double(v.y()) - mbb.max.y()) < EPSILON;
            }
            if (on_min_y || on_max_y)
                sel.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(v_neck->mmu_segmentation_facets.set(sel));
    }
    paint_max_x_side(*v_right);

    print.apply(model, config);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 20);

    // Inspect mid-height layer (layer 10):
    // 1) Inside the thin neck band (x in [-4, 4]), Extruder 1 base core must survive (>= 10 mm^2 out of ~18 mm^2 possible).
    // 2) On the thick right lobe (+X wall near x = 25), Extruder 2 must still reach ~3.0 mm deep (30% of R = 10 mm).
    const Layer *layer = object.get_layer(10);
    REQUIRE(layer != nullptr);
    const ExPolygon neck_probe(Polygon({
        Point(scale_(-4.0), scale_(-2.5)),
        Point(scale_( 4.0), scale_(-2.5)),
        Point(scale_( 4.0), scale_( 2.5)),
        Point(scale_(-4.0), scale_( 2.5)),
    }));
    double neck_base_area_mm2 = 0.0;
    double right_paint_min_x  = 1e9;
    double right_paint_max_x  = -1e9;
    for (const LayerRegion *lr : layer->regions()) {
        const int fid = lr->region().config().outer_wall_filament_id.value;
        for (const Surface &s : lr->slices.surfaces) {
            if (fid == 1) {
                for (const ExPolygon &ex : intersection_ex(s.expolygon, neck_probe))
                    neck_base_area_mm2 += ex.area() * SCALING_FACTOR * SCALING_FACTOR;
            } else if (fid == 2) {
                const BoundingBox bb = get_extents(s.expolygon);
                if (unscale<double>(bb.max.x()) > 15.0) {
                    right_paint_min_x = std::min(right_paint_min_x, unscale<double>(bb.min.x()));
                    right_paint_max_x = std::max(right_paint_max_x, unscale<double>(bb.max.x()));
                }
            }
        }
    }
    CHECK(neck_base_area_mm2 > 12.0);
    const double right_lobe_paint_depth = right_paint_max_x - right_paint_min_x;
    CHECK(right_lobe_paint_depth > 2.5);
    CHECK(right_lobe_paint_depth < 3.6);
}

TEST_CASE("Pure layer-count smoothing cap limits full-paint dome height to 32 layers", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.08"},
        {"initial_layer_print_height", "0.08"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "15"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "1"},
        {"gcode_comments", "1"},
    });

    // 40x40x12 mm box (R = 20 mm): bottom 6 mm unpainted, top 6 mm fully painted Extruder 2 on all 4 sides.
    // At 0.08 mm layer height, 0.40 * R / dz = 100 layers, which must be capped strictly at 32 layers (2.56 mm).
    Print print;
    Model model;
    Test::init_print({make_z_split_box(40.f, 40.f, 12.f, 6.f)}, print, model, config);
    ModelVolume *vol = model.objects.front()->volumes.front();
    const TriangleMesh &m = vol->mesh();
    const auto mbb = m.bounding_box();
    const double z_mid = 0.5 * (mbb.min.z() + mbb.max.z());
    TriangleSelector sel(m);
    for (int i = 0; i < int(m.its.indices.size()); ++i) {
        double min_z = 1e9, max_z = -1e9;
        for (int j = 0; j < 3; ++j) {
            const double vz = double(m.its.vertices[m.its.indices[i][j]].z());
            min_z = std::min(min_z, vz);
            max_z = std::max(max_z, vz);
        }
        if (max_z - min_z > EPSILON && min_z >= z_mid - EPSILON)
            sel.set_facet(i, EnforcerBlockerType::Extruder2);
    }
    REQUIRE(vol->mmu_segmentation_facets.set(sel));

    print.apply(model, config);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 150);

    // Boundary is at layer 75 (z = 6.0 mm).
    // Layer 80 (+5 layers) must still have a smooth tapered base core;
    // Layer 110 (+35 layers > 32-layer cap) must have zero base core.
    CHECK(layer_filament_area_mm2(object, 80, 1) > 400.0);
    CHECK(layer_filament_area_mm2(object, 110, 1) == 0.0);
}

TEST_CASE("Paint minimum wall lines normalization clamps to even values in [2, 100]", "[MultiMaterialSegmentation]")
{
    CHECK(normalize_min_paint_walls(-5) == 2);
    CHECK(normalize_min_paint_walls(0) == 2);
    CHECK(normalize_min_paint_walls(1) == 2);
    CHECK(normalize_min_paint_walls(2) == 2);
    CHECK(normalize_min_paint_walls(3) == 4);
    CHECK(normalize_min_paint_walls(5) == 6);
    CHECK(normalize_min_paint_walls(99) == 100);
    CHECK(normalize_min_paint_walls(100) == 100);
    CHECK(normalize_min_paint_walls(101) == 100);
    CHECK(normalize_min_paint_walls(500) == 100);

    const ConfigOptionDef *walls_def = print_config_def.get("mmu_segmented_region_min_walls");
    REQUIRE(walls_def != nullptr);
    CHECK(walls_def->min == 2);
    CHECK(walls_def->max == 100);
    CHECK(walls_def->step == 2);
}

TEST_CASE("Beam interlocking disables paint depth and legacy interlocking depth is ignored below 100% paint depth", "[MultiMaterialSegmentation]")
{
    // Part A: interlocking_beam = true disables paint depth cutting (side paint reaches full 10 mm center).
    {
        DynamicPrintConfig config = Test::multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"interlocking_beam", "1"},
            {"mmu_segmented_region_depth_percent", "20"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "0"},
            {"gcode_comments", "1"},
        });

        Print print;
        Model model;
        Test::init_print({make_cube(20., 20., 4.)}, print, model, config);
        paint_max_x_side(*model.objects.front()->volumes.front());
        print.apply(model, config);

        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 20);
        // With beam interlocking enabled, paint depth is disabled so Extruder 2 reaches at least the 10 mm center
        // (and protrudes slightly further due to the interlocking beams), instead of being cut down to 2 mm.
        CHECK(layer_filament_x_span_mm(object, 10, 2) >= 9.5);
    }

    // Part B: interlocking_depth > 0 is ignored when depth_percent < 100% (both even and odd layers stay at 20% = 2.0 mm).
    {
        DynamicPrintConfig config = Test::multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "0"},
            {"bottom_shell_layers", "0"},
            {"interlocking_beam", "0"},
            {"mmu_segmented_region_depth_percent", "20"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "0"},
            {"mmu_segmented_region_interlocking_depth", "6"},
            {"gcode_comments", "1"},
        });

        Print print;
        Model model;
        Test::init_print({make_cube(20., 20., 4.)}, print, model, config);
        paint_max_x_side(*model.objects.front()->volumes.front());
        print.apply(model, config);

        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 20);
        CHECK_THAT(layer_filament_x_span_mm(object, 10, 2), Catch::Matchers::WithinAbs(2.0, 0.2));
        CHECK_THAT(layer_filament_x_span_mm(object, 11, 2), Catch::Matchers::WithinAbs(2.0, 0.2));
    }
}

TEST_CASE("Top bevel smoothing is strictly per-island and localized without flooding capped columns or bridging thin ribs", "[MultiMaterialSegmentation]")
{
    // Part A: Multi-island flat top cap regression.
    // Short column (20x20x8 mm at x in [0, 20]) has its top cap and +X wall painted Extruder 2;
    // tall column (20x20x12 mm at x in [35, 55]) continues above z = 8 mm unpainted.
    // Below the 3 top penetration layers, the short column must NOT be flooded solid for 32 layers.
    {
        DynamicPrintConfig config = Test::multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "1"},
            {"top_color_penetration_layers", "1"},
            {"top_shell_thickness", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "0"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "1"},
            {"gcode_comments", "1"},
        });

        TriangleMesh short_col = make_cube(20., 20., 8.);
        TriangleMesh tall_col  = make_cube(20., 20., 12.);
        tall_col.translate(35.f, 0.f, 0.f);

        Print print;
        Model model;
        Test::init_print({short_col}, print, model, config);
        ModelObject *mo      = model.objects.front();
        ModelVolume *v_short = mo->volumes.front();
        mo->add_volume(tall_col);

        const TriangleMesh &m   = v_short->mesh();
        const auto          mbb = m.bounding_box();
        TriangleSelector    sel(m);
        for (int i = 0; i < int(m.its.indices.size()); ++i) {
            bool on_top = true, on_max_x = true;
            for (int j = 0; j < 3; ++j) {
                const auto &v = m.its.vertices[m.its.indices[i][j]];
                on_top   = on_top   && std::abs(double(v.z()) - mbb.max.z()) < EPSILON;
                on_max_x = on_max_x && std::abs(double(v.x()) - mbb.max.x()) < EPSILON;
            }
            if (on_top || on_max_x)
                sel.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(v_short->mmu_segmentation_facets.set(sel));

        print.apply(model, config);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 60);

        // Top penetration layer (layer 39) is capped in Extruder 2; below top penetration (layers 35 and 25),
        // the short column must remain a thin ~0.82 mm painted strip rather than flooding solid.
        CHECK(layer_filament_x_span_mm(object, 39, 2) >= 19.5);
        CHECK(layer_filament_x_span_mm(object, 35, 2) < 1.5);
        CHECK(layer_filament_x_span_mm(object, 25, 2) < 1.5);
    }

    // Part B: Thin rib non-bridging regression.
    // A 3.0 mm wide rib (< 2 * 1.8 mm inset_bridge) on -X has both +/-Y sides painted Extruder 2,
    // while a distant step ledge on +X (x in [10, 20], z = 8 mm) is painted Extruder 2.
    // Localized closing must NOT bridge the distant thin rib shut below z = 8 mm.
    {
        DynamicPrintConfig config = Test::multifilament_config(2, {
            {"layer_height", "0.2"},
            {"initial_layer_print_height", "0.2"},
            {"outer_wall_line_width", "0.42"},
            {"inner_wall_line_width", "0.45"},
            {"top_shell_layers", "3"},
            {"top_color_penetration_layers", "3"},
            {"top_shell_thickness", "0"},
            {"bottom_shell_layers", "0"},
            {"mmu_segmented_region_depth_percent", "0"},
            {"mmu_segmented_region_min_walls", "2"},
            {"mmu_segmented_region_smooth_transition", "1"},
            {"gcode_comments", "1"},
        });

        TriangleMesh main_blk = make_cube(20., 20., 8.);
        TriangleMesh upper    = make_cube(10., 20., 4.);
        upper.translate(0.f, 0.f, 8.f);
        TriangleMesh thin_rib = make_cube(12., 3., 8.);
        thin_rib.translate(-12.f, 8.5f, 0.f);

        Print print;
        Model model;
        Test::init_print({main_blk}, print, model, config);
        ModelObject *mo     = model.objects.front();
        ModelVolume *v_main = mo->volumes.front();
        mo->add_volume(upper);
        ModelVolume *v_rib  = mo->add_volume(thin_rib);

        {
            const TriangleMesh &m   = v_main->mesh();
            const auto          mbb = m.bounding_box();
            TriangleSelector    sel(m);
            for (int i = 0; i < int(m.its.indices.size()); ++i) {
                bool on_max_x = true, on_top = true;
                for (int j = 0; j < 3; ++j) {
                    const auto &v = m.its.vertices[m.its.indices[i][j]];
                    on_max_x = on_max_x && std::abs(double(v.x()) - mbb.max.x()) < EPSILON;
                    on_top   = on_top   && std::abs(double(v.z()) - mbb.max.z()) < EPSILON;
                }
                if (on_max_x || on_top)
                    sel.set_facet(i, EnforcerBlockerType::Extruder2);
            }
            REQUIRE(v_main->mmu_segmentation_facets.set(sel));
        }
        {
            const TriangleMesh &m   = v_rib->mesh();
            const auto          mbb = m.bounding_box();
            TriangleSelector    sel(m);
            for (int i = 0; i < int(m.its.indices.size()); ++i) {
                bool on_min_y = true, on_max_y = true;
                for (int j = 0; j < 3; ++j) {
                    const auto &v = m.its.vertices[m.its.indices[i][j]];
                    on_min_y = on_min_y && std::abs(double(v.y()) - mbb.min.y()) < EPSILON;
                    on_max_y = on_max_y && std::abs(double(v.y()) - mbb.max.y()) < EPSILON;
                }
                if (on_min_y || on_max_y)
                    sel.set_facet(i, EnforcerBlockerType::Extruder2);
            }
            REQUIRE(v_rib->mmu_segmentation_facets.set(sel));
        }

        print.apply(model, config);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() == 60);

        // Compute the rib's x-range in sliced coordinates (shifted by PrintObject centering).
        const Layer *layer36 = object.get_layer(36);
        REQUIRE(layer36 != nullptr);
        BoundingBox lbb;
        for (const LayerRegion *lr : layer36->regions())
            lbb.merge(get_extents(lr->slices.surfaces));
        REQUIRE(lbb.defined);
        // The rib occupies the leftmost 12 mm of the 32 mm total X span [lbb.min.x(), lbb.min.x() + 12 mm].
        const coord_t rib_x0 = lbb.min.x() + scale_(1.5);
        const coord_t rib_x1 = lbb.min.x() + scale_(10.0);
        const ExPolygon rib_probe(Polygon({
            Point(rib_x0, lbb.min.y()),
            Point(rib_x1, lbb.min.y()),
            Point(rib_x1, lbb.max.y()),
            Point(rib_x0, lbb.max.y()),
        }));
        double rib_base_area_mm2 = 0.0;
        for (const LayerRegion *lr : layer36->regions()) {
            if (lr->region().config().outer_wall_filament_id.value != 1)
                continue;
            for (const Surface &s : lr->slices.surfaces)
                for (const ExPolygon &ex : intersection_ex(s.expolygon, rib_probe))
                    rib_base_area_mm2 += ex.area() * SCALING_FACTOR * SCALING_FACTOR;
        }
        // Base core inside the 8.5 mm probe of the 3.0 mm rib (~1.32 mm core width -> ~11 mm^2) must survive intact.
        CHECK(rib_base_area_mm2 > 6.0);
    }
}

TEST_CASE("Same-color step shield protects fully painted upper stages above same-color step ledges", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "3"},
        {"top_color_penetration_layers", "3"},
        {"top_shell_thickness", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "20"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "1"},
        {"gcode_comments", "1"},
    });

    // Lower 20x20x8 mm block (partially painted: +X side + top ledge Extruder 2, rest Extruder 1);
    // upper 10x10x4 mm stage centered on top (z = 8..12 mm), fully painted Extruder 2 on all 4 side faces.
    TriangleMesh lower = make_cube(20., 20., 8.);
    TriangleMesh upper = make_cube(10., 10., 4.);
    upper.translate(5.f, 5.f, 8.f);

    Print print;
    Model model;
    Test::init_print({lower}, print, model, config);
    ModelObject *mo    = model.objects.front();
    ModelVolume *v_low = mo->volumes.front();
    ModelVolume *v_up  = mo->add_volume(upper);

    {
        const TriangleMesh &m   = v_low->mesh();
        const auto          mbb = m.bounding_box();
        TriangleSelector    sel(m);
        for (int i = 0; i < int(m.its.indices.size()); ++i) {
            bool on_max_x = true, on_top = true;
            for (int j = 0; j < 3; ++j) {
                const auto &v = m.its.vertices[m.its.indices[i][j]];
                on_max_x = on_max_x && std::abs(double(v.x()) - mbb.max.x()) < EPSILON;
                on_top   = on_top   && std::abs(double(v.z()) - mbb.max.z()) < EPSILON;
            }
            if (on_max_x || on_top)
                sel.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(v_low->mmu_segmentation_facets.set(sel));
    }
    {
        const TriangleMesh &m = v_up->mesh();
        TriangleSelector    sel(m);
        for (int i = 0; i < int(m.its.indices.size()); ++i) {
            double min_z = 1e9, max_z = -1e9;
            for (int j = 0; j < 3; ++j) {
                const double vz = double(m.its.vertices[m.its.indices[i][j]].z());
                min_z = std::min(min_z, vz);
                max_z = std::max(max_z, vz);
            }
            if (max_z - min_z > EPSILON)
                sel.set_facet(i, EnforcerBlockerType::Extruder2);
        }
        REQUIRE(v_up->mmu_segmentation_facets.set(sel));
    }

    print.apply(model, config);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 60);

    // Lower stage retains a large Extruder 1 base core, while the fully-painted upper stage above
    // the same-color step ledge must receive ZERO leaked Extruder 1 base core.
    CHECK(layer_filament_area_mm2(object, 20, 1) > 250.0);
    CHECK(layer_filament_area_mm2(object, 40, 1) == 0.0);
    CHECK(layer_filament_area_mm2(object, 42, 1) == 0.0);
}

TEST_CASE("Out-of-range paint base filament safely falls back without adding invalid extruders", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "20"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "0"},
        {"mmu_segmented_region_base_filament", "9"}, // Out of range for a 2-extruder printer.
        {"gcode_comments", "1"},
    });

    Print print;
    Model model;
    Test::init_print({make_cube(20., 20., 4.)}, print, model, config);
    ModelVolume *vol = model.objects.front()->volumes.front();
    // Paint every facet with Extruder 2 to also exercise append_painted_everywhere_extruders().
    TriangleSelector sel(vol->mesh());
    for (int i = 0; i < int(vol->mesh().its.indices.size()); ++i)
        sel.set_facet(i, EnforcerBlockerType::Extruder2);
    REQUIRE(vol->mmu_segmentation_facets.set(sel));

    print.apply(model, config);
    for (unsigned int ext : print.object_extruders())
        CHECK(ext < 2u);
    for (unsigned int ext : print.extruders())
        CHECK(ext < 2u);

    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 20);
    CHECK(layer_filament_area_mm2(object, 10, 2) > 390.0);
}

TEST_CASE("Variable layer height enforces the 32-layer smoothing cap", "[MultiMaterialSegmentation]")
{
    DynamicPrintConfig config = Test::multifilament_config(2, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.28"},
        {"min_layer_height", "0.08,0.08"},
        {"max_layer_height", "0.28,0.28"},
        {"outer_wall_line_width", "0.42"},
        {"inner_wall_line_width", "0.45"},
        {"top_shell_layers", "0"},
        {"bottom_shell_layers", "0"},
        {"mmu_segmented_region_depth_percent", "15"},
        {"mmu_segmented_region_min_walls", "2"},
        {"mmu_segmented_region_smooth_transition", "1"},
        {"gcode_comments", "1"},
    });

    // 40x40x12 mm box split at z = 4.0 mm: lower 4 mm unpainted, upper 8 mm fully painted Extruder 2.
    // Thick 0.28 mm layers span the seam (z <= 4.3 mm), then transition to thin 0.08 mm layers above.
    // Uncapped dome_h (~27 * 0.28 = 7.56 mm) would span ~90 thin layers; the 32-layer cap must stop it at <= 32 layers.
    Print print;
    Model model;
    Test::init_print({make_z_split_box(40.f, 40.f, 12.f, 4.f)}, print, model, config);
    ModelObject *mo  = model.objects.front();
    ModelVolume *vol = mo->volumes.front();
    const TriangleMesh &m = vol->mesh();
    const double z_split  = m.bounding_box().min.z() + 4.0;
    TriangleSelector sel(m);
    for (int i = 0; i < int(m.its.indices.size()); ++i) {
        double min_z = 1e9, max_z = -1e9;
        for (int j = 0; j < 3; ++j) {
            const double vz = double(m.its.vertices[m.its.indices[i][j]].z());
            min_z = std::min(min_z, vz);
            max_z = std::max(max_z, vz);
        }
        if (max_z - min_z > EPSILON && min_z >= z_split - EPSILON)
            sel.set_facet(i, EnforcerBlockerType::Extruder2);
    }
    REQUIRE(vol->mmu_segmentation_facets.set(sel));
    mo->layer_height_profile.set(std::vector<coordf_t>{
        0.0, 0.28, 4.3, 0.28, 4.3, 0.08, 12.0, 0.08,
    });

    print.apply(model, config);
    PrintObject &object = *print.get_object(0);
    object.slice();

    // Locate the first fully-painted layer right above z = 4.0 mm.
    size_t seam_layer = 0;
    for (size_t z = 0; z < object.layers().size(); ++z) {
        if (object.get_layer(int(z))->slice_z > 4.0 + EPSILON) {
            seam_layer = z;
            break;
        }
    }
    REQUIRE(seam_layer > 0);
    REQUIRE(seam_layer + 40 < object.layers().size());

    // Early layers above the seam retain the smooth tapered base core;
    // at +33 layers (strictly past the 32-layer cap) base core must be completely gone.
    CHECK(layer_filament_area_mm2(object, seam_layer + 3, 1) > 400.0);
    CHECK(layer_filament_area_mm2(object, seam_layer + 33, 1) == 0.0);
}
