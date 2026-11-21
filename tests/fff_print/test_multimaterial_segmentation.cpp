#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

// MultiMaterialSegmentation.hpp declares boost::polygon traits for ColoredLine, so boost::polygon must be included first.
#include <boost/polygon/polygon.hpp>

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/MultiMaterialSegmentation.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/TriangleSelector.hpp"
#include "libslic3r/libslic3r.h"

#include "test_helpers.hpp"

using namespace Slic3r;

namespace {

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

// A prism `height` mm tall over an outline that is star-shaped about the origin.
// Facets 2 * i and 2 * i + 1 are the side face over the outline edge that starts at point i.
indexed_triangle_set make_star_prism(const Polygon &outline, float height)
{
    indexed_triangle_set its;
    const int            n = int(outline.size());
    for (float z : {0.f, height})
        for (const Point &point : outline.points)
            its.vertices.emplace_back(unscale<float>(point.x()), unscale<float>(point.y()), z);
    its.vertices.emplace_back(0.f, 0.f, 0.f);
    its.vertices.emplace_back(0.f, 0.f, height);
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        its.indices.emplace_back(i, j, n + j);
        its.indices.emplace_back(i, n + j, n + i);
    }
    for (int i = 0; i < n; ++i) {
        const int j = (i + 1) % n;
        its.indices.emplace_back(2 * n, j, i);
        its.indices.emplace_back(2 * n + 1, n + i, n + j);
    }
    return its;
}

// The filament whose painted region holds `point`, or 0 when no region does.
int filament_at(const std::vector<ExPolygons> &regions_by_filament, const Point &point)
{
    for (size_t idx = 0; idx < regions_by_filament.size(); ++idx)
        for (const ExPolygon &region : regions_by_filament[idx])
            if (region.contains(point))
                return int(idx) + 1;
    return 0;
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

TEST_CASE("A painted stripe of a wavy outline colors the region behind it", "[MultiMaterialSegmentation]")
{
    // The outline is a circle whose radius waves `waves` times by `amplitude` of the radius, stretched along Y by `stretch`.
    // Its side is painted in stripes of `stripe` edges that cycle through `filaments` filaments.
    const auto [waves, amplitude, stretch, filaments, stripe] =
        GENERATE(table<int, double, double, int, int>({{5, 0.4, 3., 2, 12}, {8, 0.4, 2., 3, 8}, {9, 0.1, 3., 2, 4}}));
    CAPTURE(waves, amplitude, stretch, filaments, stripe);

    const int    points = 48;
    const double radius = 8.;
    Polygon      outline;
    for (int i = 0; i < points; ++i) {
        const double angle = 2. * PI * i / points;
        const double r     = radius * (1. + amplitude * std::sin(waves * angle));
        outline.points.emplace_back(scaled<coord_t>(r * std::cos(angle)), scaled<coord_t>(stretch * r * std::sin(angle)));
    }

    // Three layers, so that the middle one is colored by the painted side alone.
    DynamicPrintConfig config = Test::multifilament_config(filaments, {
        {"layer_height", "0.2"},
        {"initial_layer_print_height", "0.2"},
        {"gcode_comments", "1"}, // Match init_print so the second apply changes only the model.
    });

    Print print;
    Model model;
    Test::init_print({TriangleMesh(make_star_prism(outline, 0.6f))}, print, model, config);
    ModelVolume     &volume = *model.objects.front()->volumes.front();
    TriangleSelector selector(volume.mesh());
    for (int i = 0; i < points; ++i)
        for (int facet : {2 * i, 2 * i + 1})
            selector.set_facet(facet, EnforcerBlockerType(1 + (i / stripe) % filaments));
    REQUIRE(volume.mmu_segmentation_facets.set(selector));
    print.apply(model, config);

    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 3);
    const std::vector<ExPolygons> regions = multi_material_segmentation_by_painting(object, [] {})[1];

    std::vector<int> expected, found;
    for (int first = 0; first < points; first += stripe) {
        // 0.1 mm inside the outline, at the middle of the stripe's middle edge.
        const Vec2d a      = outline[first + stripe / 2].cast<double>();
        const Vec2d b      = outline[(first + stripe / 2 + 1) % points].cast<double>();
        const Vec2d inward = Vec2d(a.y() - b.y(), b.x() - a.x()).normalized();
        const Vec2d probe  = 0.5 * (a + b) + scaled<double>(0.1) * inward;
        expected.push_back(1 + (first / stripe) % filaments);
        found.push_back(filament_at(regions, Point(coord_t(probe.x()), coord_t(probe.y())) - object.center_offset()));
    }
    CHECK(found == expected);
}
