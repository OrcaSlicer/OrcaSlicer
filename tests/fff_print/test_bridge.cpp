#include <catch2/catch_all.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include "libslic3r/AABBTreeLines.hpp"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Geometry.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/PrintBase.hpp"
#include "libslic3r/PrintConfig.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/TriangleMesh.hpp"
#include "libslic3r/libslic3r.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "test_helpers.hpp"

using namespace Slic3r;
using namespace Slic3r::Test;

namespace {

// Two 10x20x6mm pillars 10mm apart in one filament, bridged at z=[5,6] by a 10x20mm deck in another, the way a
// painted underside of a bridge is segmented. The deck's first layer (print_z 5.2) lies entirely over the gap,
// next to the tops of the pillars on the same layer.
DynamicPrintConfig painted_bridge_config(const char *wall_generator, bool thick_bridges = false, bool extra_perimeters = false)
{
    return multifilament_config(2, {
        { "wall_generator",                wall_generator },
        { "layer_height",                  0.2 },
        { "initial_layer_print_height",    0.2 },
        { "wall_loops",                    2 },
        { "sparse_infill_density",         "15%" },
        { "bottom_shell_layers",           3 },
        { "outer_wall_line_width",         0.42 },
        { "inner_wall_line_width",         0.45 },
        { "detect_overhang_wall",          true },
        { "extra_perimeters_on_overhangs", extra_perimeters },
        { "thick_bridges",                 thick_bridges },
        { "enable_support",                false },
        { "enable_prime_tower",            false },
    });
}

void painted_bridge(Print &print, Model &model, const DynamicPrintConfig &config, bool reverse_filaments = false,
                    const DynamicPrintConfig &deck_config = DynamicPrintConfig(), double pillar_height = 6.)
{
    ModelObject *object = model.add_object();
    object->name = "painted_bridge.stl";
    TriangleMesh pillars = make_cube(10., 20., pillar_height);
    TriangleMesh far_pillar = make_cube(10., 20., pillar_height);
    far_pillar.translate(20.f, 0.f, 0.f);
    pillars.merge(far_pillar);
    object->add_volume(std::move(pillars))->config.set("extruder", reverse_filaments ? 2 : 1);
    TriangleMesh deck = make_cube(10., 20., 1.);
    deck.translate(10.f, 0.f, 5.f);
    ModelVolume *deck_volume = object->add_volume(std::move(deck));
    deck_volume->config.set("extruder", reverse_filaments ? 1 : 2);
    deck_volume->config.apply(deck_config);
    object->add_instance();
    object->ensure_on_bed();

    print.apply(model, config);
    print.set_status_silent();
    print.process();
}

// The first layer of the deck, with the regions of the deck and of the pillars on it.
struct DeckLayer
{
    const Layer       *layer   = nullptr;
    const LayerRegion *deck    = nullptr;
    const LayerRegion *pillars = nullptr;
};

DeckLayer deck_layer(const Print &print)
{
    DeckLayer out;
    for (const Layer *layer : print.objects().front()->layers())
        if (std::abs(layer->print_z - 5.2) < EPSILON)
            out.layer = layer;
    if (out.layer != nullptr)
        for (const LayerRegion *layerm : out.layer->regions())
            if (! layerm->slices.empty())
                (get_extents(layerm->slices.surfaces).size().x() < scaled(15.) ? out.deck : out.pillars) = layerm;
    return out;
}

// A 30x30x2mm roof over a 5mm high frame with a 20x20mm opening, so that the bridge has walls all around. The roof may
// have a 6x6mm hole in its middle. A ledge beside the frame ends on the first layer of the roof, as a top surface.
void roofed_frame(Print &print, const DynamicPrintConfig &bridge_config, bool with_hole = false)
{
    TriangleMesh mesh;
    auto add_frame = [&mesh](float width, float z, float height) {
        for (const float offset : { 0.f, 30.f - width }) {
            TriangleMesh along_y = make_cube(width, 30., height);
            along_y.translate(offset, 0.f, z);
            mesh.merge(along_y);
            TriangleMesh along_x = make_cube(30., width, height);
            along_x.translate(0.f, offset, z);
            mesh.merge(along_x);
        }
    };
    add_frame(5.f, 0.f, 5.f);
    add_frame(with_hole ? 12.f : 15.f, 5.f, 2.f);
    TriangleMesh ledge = make_cube(10., 30., 5.2);
    ledge.translate(30.f, 0.f, 0.f);
    mesh.merge(ledge);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height",                  0.2 },
        { "initial_layer_print_height",    0.2 },
        { "sparse_infill_density",         "15%" },
        { "sparse_infill_pattern",         "rectilinear" },
        { "internal_solid_infill_pattern", "rectilinear" },
        { "top_surface_pattern",           "rectilinear" },
        { "bottom_shell_layers",           3 },
        { "top_shell_layers",              3 },
        { "enable_support",                false },
    });
    config.apply(bridge_config);
    init_and_process_print({ mesh }, print, config);
}

// A 2mm high disc of 18mm radius on a 5mm high post of 5mm radius, with edges as coarse as those of most models.
void cap_on_a_post(Print &print, const DynamicPrintConfig &bridge_config)
{
    TriangleMesh mesh = make_cylinder(5., 5., 2. * PI / 96.);
    TriangleMesh cap  = make_cylinder(18., 2., 2. * PI / 96.);
    cap.translate(0.f, 0.f, 5.f);
    mesh.merge(cap);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "layer_height", 0.2 }, { "initial_layer_print_height", 0.2 }, { "wall_loops", 2 }, { "enable_support", false } });
    config.apply(bridge_config);
    init_and_process_print({ mesh }, print, config);
}

// The first layer of the roof.
const LayerRegion *roof_region(const Print &print)
{
    for (const Layer *layer : print.objects().front()->layers())
        if (std::abs(layer->print_z - 5.2) < EPSILON)
            return layer->regions().front();
    return nullptr;
}

// A 30x20x2mm deck on a 10x20x5mm block at one of its ends, so that it reaches 20mm out into the air. Returns the config.
DynamicPrintConfig cantilever(Print &print, Model &model, const DynamicPrintConfig &bridge_config)
{
    TriangleMesh mesh = make_cube(10., 20., 5.);
    TriangleMesh deck = make_cube(30., 20., 2.);
    deck.translate(0.f, 0.f, 5.f);
    mesh.merge(deck);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "wall_loops",                 2 },
        { "enable_support",             false },
    });
    config.apply(bridge_config);
    init_print({ mesh }, print, model, config);
    print.process();
    return config;
}

DynamicPrintConfig bridge_fill_config(const char *pattern, const char *order = "default", bool global_fill = false)
{
    DynamicPrintConfig config;
    config.set_deserialize_strict({ { "bridge_pattern", pattern }, { "cantilever_bridge_pattern", pattern },
                                    { "bridge_fill_order", order }, { "bridge_global_fill", global_fill } });
    return config;
}

// Length of the bridge lines of a region, of those as thick as waves and of the others.
std::pair<double, double> wave_and_other_lines(const LayerRegion &region)
{
    std::pair<double, double> lengths{ 0., 0. };
    for_each_extrusion_path(region.fills, [&lengths](const ExtrusionPath &path) {
        if (path.role() == erBridgeInfill)
            (path.height > 0.4 ? lengths.first : lengths.second) += unscale<double>(path.length());
    });
    return lengths;
}

// Length of the paths of `entities` running closer to the Y axis than to the X axis, the direction of the
// boundaries between the deck and the pillars, keeping only the lines `keep` accepts.
template<typename Keep>
double y_running_length(const ExtrusionEntityCollection &entities, Keep &&keep)
{
    double length = 0.;
    for_each_extrusion_path(entities, [&length, &keep](const ExtrusionPath &path) {
        for (const Line &line : path.polyline.to_polyline().lines())
            if (std::abs(line.b.y() - line.a.y()) > std::abs(line.b.x() - line.a.x()) && keep(line))
                length += unscale<double>(line.length());
    });
    return length;
}

// A nut trap 10mm across and 5mm deep below a 2mm roof with a round hole, partially bridged.
void partially_bridged_nut_trap(Print &print, float hole_radius, const DynamicPrintConfig &bridge_config)
{
    TriangleMesh mesh;
    auto add_walls = [&mesh](int sides, float distance, float z, float height) {
        for (int i = 0; i < sides; ++ i) {
            TriangleMesh wall = make_cube(24., 10., height);
            wall.translate(-12.f, distance, z);
            wall.rotate_z(float(2. * PI * i / sides));
            mesh.merge(wall);
        }
    };
    add_walls(6, 5.f, 0.f, 5.f);
    add_walls(24, hole_radius, 5.f, 2.f);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "layer_height", 0.2 }, { "initial_layer_print_height", 0.2 }, { "wall_loops", 2 }, { "enable_support", false },
                                    { "inner_wall_line_width", 0.45 }, { "outer_wall_line_width", 0.42 },
                                    { "counterbore_hole_bridging", "partiallybridge" } });
    config.apply(bridge_config);
    init_and_process_print({ mesh }, print, config);
}

} // namespace

TEST_CASE("A bridge in another filament is anchored on its neighbours", "[Bridge]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    const bool thick_bridges = GENERATE(false, true);
    const bool extra_perimeters = GENERATE(false, true);
    const bool reverse_filaments = GENERATE(false, true);
    CAPTURE(wall_generator, thick_bridges, extra_perimeters, reverse_filaments);

    Print print;
    Model model;
    painted_bridge(print, model, painted_bridge_config(wall_generator, thick_bridges, extra_perimeters), reverse_filaments);
    const auto [layer, deck, pillars] = deck_layer(print);
    REQUIRE(layer != nullptr);
    REQUIRE(deck != nullptr);
    REQUIRE(pillars != nullptr);
    const BoundingBox gap        = get_extents(diff_ex(layer->lslices, layer->lower_layer->lslices));
    const double      line_width = pillars->flow(frExternalPerimeter).width();

    // The deck has no walls along the pillars, where they would be laid in mid air.
    CHECK(y_running_length(deck->perimeters, [](const Line &) { return true; }) < 1.);
    // The pillars keep their walls away from the deck.
    CHECK(y_running_length(pillars->perimeters, [&gap](const Line &line) {
        const coord_t x = (line.a.x() + line.b.x()) / 2;
        return x < gap.min.x() - scaled(5.) || x > gap.max.x() + scaled(5.);
    }) > 2. * 15.);

    // The deck takes a strip of the tops of the pillars to anchor on, which leaves the outer wall of the object to the
    // pillars.
    const ExPolygons anchors = intersection_ex(deck->slices.surfaces, layer->lower_layer->lslices);
    CHECK(area(anchors) > 0.75 * line_width * 2. * 15. / SCALING_FACTOR / SCALING_FACTOR);
    CHECK(area(diff_ex(anchors, offset(layer->lslices, float(scaled(-line_width)) + SCALED_EPSILON))) < sqr(scale_(0.01)));
    CHECK(area(intersection_ex(deck->fill_expolygons, pillars->fill_expolygons)) < sqr(scale_(0.01)));

    // The deck is bridged across the gap, and away from the outer surface the bridge reaches on over the strip.
    double along = 0.;
    double across = 0.;
    size_t anchored = 0;
    for_each_extrusion_path(deck->fills, [&](const ExtrusionPath &path) {
        if (path.role() != erBridgeInfill)
            return;
        for (const Line &line : path.polyline.to_polyline().lines()) {
            const bool along_x = std::abs(line.b.x() - line.a.x()) > std::abs(line.b.y() - line.a.y());
            (along_x ? along : across) += unscale<double>(line.length());
            if (! along_x || std::abs(line.a.y() - gap.center().y()) > gap.size().y() / 2 - scaled(2.))
                continue;
            INFO("span: " << unscale<double>(line.a.x()) << " -> " << unscale<double>(line.b.x()) << " at " << unscale<double>(line.a.y()));
            CHECK(unscale<double>(gap.min.x() - std::min(line.a.x(), line.b.x())) + path.width / 2. > 0.75 * line_width);
            CHECK(unscale<double>(std::max(line.a.x(), line.b.x()) - gap.max.x()) + path.width / 2. > 0.75 * line_width);
            ++ anchored;
        }
    });
    CHECK(along > 100.);
    CHECK(across < along / 4.);
    CHECK(anchored > 10);

    // The bridge does not run over the extrusions of the pillars.
    Polygons bridge_footprint;
    for_each_extrusion_path(deck->fills, [&bridge_footprint](const ExtrusionPath &path) {
        if (path.role() == erBridgeInfill)
            path.polygons_covered_by_width(bridge_footprint, 0.f);
    });
    Polygons pillar_footprint = pillars->perimeters.polygons_covered_by_width(0.f);
    polygons_append(pillar_footprint, pillars->fills.polygons_covered_by_width(0.f));
    CHECK(area(intersection_ex(union_ex(bridge_footprint), union_ex(pillar_footprint))) < 0.05 * 2. * 20. / SCALING_FACTOR / SCALING_FACTOR);
}

TEST_CASE("A bridge in another filament is anchored on a neighbour two walls thin", "[Bridge]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    // A wall as thin across the middle splits the lid into two bridges, with a line of the tube between them.
    const bool divided = GENERATE(false, true);
    CAPTURE(wall_generator, divided);

    // A 20x20x6mm square tube with walls two outer walls thick in one filament, closed at z=[5,6] by a lid in another,
    // the way a painted sacrificial layer over a hole is segmented.
    const double wall = 2. * 0.42;
    TriangleMesh tube = make_cube(wall, 20., 6.);
    // The other sides: x, y, size x, size y.
    const std::array<std::array<double, 4>, 4> sides{ { { 20. - wall, 0., wall, 20. }, { wall, 0., 20. - 2. * wall, wall },
                                                        { wall, 20. - wall, 20. - 2. * wall, wall }, { 10. - wall / 2., wall, wall, 20. - 2. * wall } } };
    for (size_t i = 0; i < (divided ? 4 : 3); ++ i) {
        TriangleMesh side = make_cube(sides[i][2], sides[i][3], 6.);
        side.translate(float(sides[i][0]), float(sides[i][1]), 0.f);
        tube.merge(side);
    }
    Model model;
    ModelObject *object = model.add_object();
    object->name = "painted_lid.stl";
    object->add_volume(std::move(tube))->config.set("extruder", 1);
    for (const double x : divided ? std::vector<double>{ wall, 10. + wall / 2. } : std::vector<double>{ wall }) {
        TriangleMesh lid = make_cube(divided ? 10. - 1.5 * wall : 20. - 2. * wall, 20. - 2. * wall, 1.);
        lid.translate(float(x), float(wall), 5.f);
        object->add_volume(std::move(lid))->config.set("extruder", 2);
    }
    object->add_instance();
    object->ensure_on_bed();
    Print print;
    print.apply(model, painted_bridge_config(wall_generator));
    print.set_status_silent();
    print.process();

    const Layer *layer = nullptr;
    for (const Layer *l : print.objects().front()->layers())
        if (std::abs(l->print_z - 5.2) < EPSILON)
            layer = l;
    REQUIRE(layer != nullptr);
    const auto contains = [](const ExPolygons &expolys, const Point &pt) {
        return std::any_of(expolys.begin(), expolys.end(), [&pt](const ExPolygon &expoly) { return expoly.contains(pt); });
    };
    // A point inside the lid, off the middle wall.
    const Point        in_lid      = get_extents(layer->lslices).center() + Point(scaled(5.), 0);
    const LayerRegion *lid_region  = nullptr;
    const LayerRegion *tube_region = nullptr;
    for (const LayerRegion *layerm : layer->regions())
        if (! layerm->slices.empty())
            (contains(to_expolygons(layerm->slices.surfaces), in_lid) ? lid_region : tube_region) = layerm;
    REQUIRE(lid_region != nullptr);
    REQUIRE(tube_region != nullptr);

    // The tube keeps its outer wall around the outline of the object, and the lid has no walls in mid air.
    double longest_loop = 0.;
    for (const ExtrusionEntity *entity : tube_region->perimeters.flatten().entities)
        if (entity->is_loop())
            longest_loop = std::max(longest_loop, unscale<double>(entity->length()));
    CHECK(longest_loop > 4. * 18.);
    double lid_walls = 0.;
    for_each_extrusion_path(lid_region->perimeters, [&lid_walls](const ExtrusionPath &path) { lid_walls += unscale<double>(path.length()); });
    CHECK(lid_walls < 1.);

    // The lid is bridged from the top of one wall of the tube to the top of another.
    size_t spans = 0;
    size_t anchored = 0;
    for_each_extrusion_path(lid_region->fills, [&](const ExtrusionPath &path) {
        if (path.role() != erBridgeInfill)
            return;
        for (const Line &line : path.polyline.to_polyline().lines())
            if (line.length() > scaled(8.)) {
                ++ spans;
                anchored += size_t(contains(layer->lower_layer->lslices, line.a) && contains(layer->lower_layer->lslices, line.b));
            }
    });
    CHECK(spans > 10);
    CHECK(anchored > spans * 9 / 10);
}

TEST_CASE("Regions sharing their walls keep them where a bridge of one is anchored on the other", "[Bridge]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    // Total length and open paths of the walls on the first layer of the deck, and the strip the deck took.
    const auto walls = [wall_generator](const DynamicPrintConfig &deck_config) {
        Print print;
        Model model;
        painted_bridge(print, model, painted_bridge_config(wall_generator), false, deck_config);
        const auto [layer, deck, pillars] = deck_layer(print);
        REQUIRE(layer != nullptr);
        double length = 0.;
        size_t open   = 0;
        for (const LayerRegion *layerm : layer->regions()) {
            for_each_extrusion_path(layerm->perimeters, [&length](const ExtrusionPath &path) { length += unscale<double>(path.length()); });
            for (const ExtrusionEntity *entity : layerm->perimeters.flatten().entities)
                open += size_t(! entity->is_loop());
        }
        const double anchor = deck == nullptr ? 0. : area(intersection_ex(deck->slices.surfaces, layer->lower_layer->lslices));
        return std::make_tuple(length, open, anchor);
    };

    // The deck differs only in its infill, so the walls are shared as on a single region.
    DynamicPrintConfig shared;
    shared.set_deserialize_strict({ { "extruder", "1" }, { "sparse_infill_density", "20%" } });
    DynamicPrintConfig single;
    single.set_deserialize_strict("extruder", "1");
    const auto [shared_length, shared_open, shared_anchor] = walls(shared);
    const auto [single_length, single_open, single_anchor] = walls(single);

    CHECK(shared_anchor > 0.);
    CHECK(shared_open == single_open);
    CHECK_THAT(shared_length, Catch::Matchers::WithinAbs(single_length, 0.01));
}

TEST_CASE("The anchor of a bridge in another filament replaces the outer wall of the neighbour", "[Bridge]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    const bool  wider_deck     = GENERATE(false, true);
    CAPTURE(wall_generator, wider_deck);

    // The walls of the deck or of the pillars are wider than those of the other.
    DynamicPrintConfig wide;
    wide.set_deserialize_strict({ { "outer_wall_line_width", "0.6" }, { "inner_wall_line_width", "0.6" } });
    DynamicPrintConfig narrow;
    narrow.set_deserialize_strict({ { "outer_wall_line_width", "0.42" }, { "inner_wall_line_width", "0.45" } });
    DynamicPrintConfig config = painted_bridge_config(wall_generator);
    config.apply(wider_deck ? narrow : wide);
    const DynamicPrintConfig deck_config = wider_deck ? wide : narrow;
    Print print;
    Model model;
    painted_bridge(print, model, config, false, deck_config);
    const auto [layer, deck, pillars] = deck_layer(print);
    REQUIRE(layer != nullptr);
    REQUIRE(deck != nullptr);
    REQUIRE(pillars != nullptr);
    const double  mm2   = SCALING_FACTOR * SCALING_FACTOR;
    const coord_t outer = pillars->flow(frExternalPerimeter).scaled_width();
    const coord_t inner = pillars->flow(frPerimeter).scaled_width();

    // The strip is as wide as the outer wall of the pillars, along both sides of the gap but for the outline.
    const double outer_mm = unscale<double>(outer);
    const double strip    = area(intersection_ex(deck->slices.surfaces, layer->lower_layer->lslices)) * mm2;
    CHECK_THAT(strip, Catch::Matchers::WithinRel(2. * outer_mm * (20. - 2. * outer_mm), 0.05));

    // The tops of the pillars along the gap, as deep as their outer wall and half the inner one, are covered once.
    const ExPolygons gap  = diff_ex(layer->lslices, layer->lower_layer->lslices);
    const ExPolygons band = intersection_ex(diff_ex(offset_ex(gap, float(outer + inner / 2)), gap), offset(layer->lslices, float(- scale_(1.))));
    Polygons covered;
    for (const LayerRegion *layerm : layer->regions()) {
        layerm->perimeters.polygons_covered_by_width(covered, 0.f);
        layerm->thin_fills.polygons_covered_by_width(covered, 0.f);
        layerm->fills.polygons_covered_by_width(covered, 0.f);
    }
    Polygons bridge;
    for_each_extrusion_path(deck->fills, [&bridge](const ExtrusionPath &path) {
        if (path.role() == erBridgeInfill)
            path.polygons_covered_by_width(bridge, 0.f);
    });
    const double uncovered = area(diff_ex(band, covered)) * mm2;
    const double doubled   = area(intersection_ex(union_ex(bridge), union_ex(pillars->perimeters.polygons_covered_by_width(0.f)))) * mm2;
    CHECK(uncovered < 1.5);
    CHECK(doubled < 2.5);
}

TEST_CASE("A bridge in another filament takes no strip of a top surface of its neighbours", "[Bridge]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    // The pillars end on the first layer of the deck, which leaves their tops uncovered.
    Print print;
    Model model;
    painted_bridge(print, model, painted_bridge_config(wall_generator), false, DynamicPrintConfig(), 5.2);
    const auto [layer, deck, pillars] = deck_layer(print);
    REQUIRE(layer != nullptr);
    REQUIRE(deck != nullptr);
    REQUIRE(pillars != nullptr);
    CHECK(area(intersection_ex(deck->slices.surfaces, layer->lower_layer->lslices)) * SCALING_FACTOR * SCALING_FACTOR < 0.01);

    // The deck still has no walls in mid air along the pillars, and is bridged across the gap.
    CHECK(y_running_length(deck->perimeters, [](const Line &) { return true; }) < 1.);
    double along  = 0.;
    double across = 0.;
    for_each_extrusion_path(deck->fills, [&along, &across](const ExtrusionPath &path) {
        if (path.role() == erBridgeInfill)
            for (const Line &line : path.polyline.to_polyline().lines())
                (std::abs(line.b.x() - line.a.x()) > std::abs(line.b.y() - line.a.y()) ? along : across) += unscale<double>(line.length());
    });
    CHECK(along > 100.);
    CHECK(across < along / 4.);
}

TEST_CASE("The anchor of a bridge in another filament follows the settings it is reprocessed with", "[Bridge]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    // The first change reprocesses the walls, the second one only the infill.
    const auto change = GENERATE(std::make_pair("outer_wall_line_width", "0.6"), std::make_pair("bridge_angle", "45"));
    CAPTURE(wall_generator, change.first);

    const auto summary = [](const Print &print) {
        const auto [layer, deck, pillars] = deck_layer(print);
        REQUIRE(deck != nullptr);
        double bridge = 0.;
        for_each_extrusion_path(deck->fills, [&bridge](const ExtrusionPath &path) {
            if (path.role() == erBridgeInfill)
                bridge += unscale<double>(path.length());
        });
        return std::make_pair(unscale<double>(unscale<double>(area(to_expolygons(deck->slices.surfaces)))), bridge);
    };

    DynamicPrintConfig config = painted_bridge_config(wall_generator);
    Print print;
    Model model;
    painted_bridge(print, model, config);
    config.set_deserialize_strict(change.first, change.second);
    print.apply(model, config);
    print.process();

    Print fresh_print;
    Model fresh_model;
    painted_bridge(fresh_print, fresh_model, config);

    const auto [deck_area, bridge_length] = summary(print);
    const auto [fresh_deck_area, fresh_bridge_length] = summary(fresh_print);
    CHECK_THAT(deck_area, Catch::Matchers::WithinRel(fresh_deck_area, 1e-6));
    CHECK_THAT(bridge_length, Catch::Matchers::WithinRel(fresh_bridge_length, 1e-6));
}

TEST_CASE("The loops of a bridge print in order, each beside the one before it", "[Bridge]")
{
    const char  *pattern       = GENERATE("contourconcentric", "spiralinset");
    const char  *order         = GENERATE("default", "inward", "outward");
    const bool   thick_bridges = GENERATE(false, true);
    const double density       = GENERATE(50., 80., 100., 120.);
    CAPTURE(pattern, order, thick_bridges, density);

    DynamicPrintConfig config = bridge_fill_config(pattern, order);
    config.set_deserialize_strict({ { "thick_bridges", thick_bridges }, { "bridge_density", density } });
    Print print;
    roofed_frame(print, config);
    const LayerRegion *roof = roof_region(print);
    REQUIRE(roof != nullptr);
    const Flow   flow    = roof->bridging_flow(frSolidInfill, thick_bridges);
    const double spacing = flow.spacing() / (0.01 * density);

    ExPolygons bridge;
    for (const Surface &surface : roof->fill_surfaces.surfaces)
        if (surface.surface_type == stBottomBridge)
            bridge.emplace_back(surface.expolygon);
    REQUIRE(bridge.size() == 1);
    const Point center = get_extents(bridge).center();

    // How far from the center of the opening the square loops run.
    std::vector<double> distances;
    double              volume = 0.;
    for_each_extrusion_path(roof->fills, [&](const ExtrusionPath &path) {
        if (path.role() != erBridgeInfill)
            return;
        for (const Point &point : path.polyline.to_polyline().points)
            distances.emplace_back(unscale<double>((point - center).cwiseAbs().maxCoeff()));
        volume += path.mm3_per_mm * unscale<double>(path.length());
        CHECK_THAT(path.height, Catch::Matchers::WithinAbs(flow.height(), 0.001));
    });
    REQUIRE(! distances.empty());

    // Inwards it starts over the frame and ends in the middle of the opening, without ever stepping back a loop. The
    // outer loops have rounded corners, which lie a little closer to the center than their sides.
    if (std::string(order) == "outward")
        std::reverse(distances.begin(), distances.end());
    CHECK(distances.front() > 10.);
    CHECK(distances.back() < 2. * spacing);
    for (size_t i = 1; i < distances.size(); ++ i)
        CHECK(distances[i] < distances[i - 1] + 0.75 * spacing);

    // It lays the material the density asks for.
    const double expected = area(bridge) * SCALING_FACTOR * SCALING_FACTOR * flow.mm3_per_mm() / spacing;
    CHECK_THAT(volume, Catch::Matchers::WithinRel(expected, 0.05));
}

TEST_CASE("Global fill prints the lines of a bridge in one sweep across its hole", "[Bridge]")
{
    // How often a line lies before the one printed ahead of it, across the bridge.
    auto steps_back = [](bool global_fill) {
        Print print;
        DynamicPrintConfig config = bridge_fill_config("rectilinear", "default", global_fill);
        config.set_deserialize_strict({ { "bridge_angle", 90 } });
        roofed_frame(print, config, true);
        const LayerRegion *roof = roof_region(print);
        REQUIRE(roof != nullptr);
        std::vector<coord_t> lines;
        for_each_extrusion_path(roof->fills, [&lines](const ExtrusionPath &path) {
            if (path.role() == erBridgeInfill)
                for (const Line &line : path.polyline.to_polyline().lines())
                    if (std::abs(line.b.x() - line.a.x()) < SCALED_EPSILON && line.length() > scaled(2.))
                        lines.emplace_back(line.a.x());
        });
        REQUIRE(lines.size() > 40);
        if (lines.front() > lines.back())
            std::reverse(lines.begin(), lines.end());
        size_t steps = 0;
        for (size_t i = 1; i < lines.size(); ++ i)
            steps += lines[i] < lines[i - 1] - SCALED_EPSILON;
        return steps;
    };
    CHECK(steps_back(false) > 0);
    CHECK(steps_back(true) == 0);
}

TEST_CASE("One-way Rectilinear prints each bridge line on its own, from the same side", "[Bridge]")
{
    // The lines along Y of a bridge with a hole, in the order they print.
    auto bridge_lines = [](const char *pattern) {
        DynamicPrintConfig config = bridge_fill_config(pattern);
        config.set_deserialize_strict({ { "bridge_angle", 90 } });
        Print print;
        roofed_frame(print, config, true);
        const LayerRegion *roof = roof_region(print);
        REQUIRE(roof != nullptr);
        std::vector<Lines> paths;
        for_each_extrusion_path(roof->fills, [&paths](const ExtrusionPath &path) {
            if (path.role() == erBridgeInfill)
                paths.emplace_back(path.polyline.to_polyline().lines());
        });
        return paths;
    };
    auto length = [](const std::vector<Lines> &paths) {
        double sum = 0.;
        for (const Lines &lines : paths)
            for (const Line &line : lines)
                if (std::abs(line.b.x() - line.a.x()) < SCALED_EPSILON)
                    sum += unscale<double>(line.length());
        return sum;
    };

    const std::vector<Lines> paths = bridge_lines("onewayrectilinear");
    REQUIRE(paths.size() > 40);
    const bool   up    = paths.front().front().b.y() > paths.front().front().a.y();
    const bool   right = paths.back().front().a.x() > paths.front().front().a.x();
    for (size_t i = 0; i < paths.size(); ++ i) {
        REQUIRE(paths[i].size() == 1);
        const Line &line = paths[i].front();
        CHECK(std::abs(line.b.x() - line.a.x()) < SCALED_EPSILON);
        CHECK((line.b.y() > line.a.y()) == up);
        // Each beside the one before it, also across the hole.
        if (i > 0)
            CHECK((right ? line.a.x() - paths[i - 1].front().a.x() : paths[i - 1].front().a.x() - line.a.x()) > - SCALED_EPSILON);
    }
    // They are the lines of Rectilinear.
    CHECK_THAT(length(paths), Catch::Matchers::WithinRel(length(bridge_lines("rectilinear")), 0.03));
}

TEST_CASE("The bridge fill settings change only the external bridges", "[Bridge]")
{
    // The volume of the fills of each role on each layer, and whether they keep their order.
    auto other_fills = [](const DynamicPrintConfig &config) {
        Print print;
        roofed_frame(print, config);
        std::map<std::tuple<double, ExtrusionRole, bool>, double> volumes;
        for (const Layer *layer : print.objects().front()->layers())
            for (const ExtrusionEntity *entity : layer->regions().front()->fills.entities) {
                const auto *fill = dynamic_cast<const ExtrusionEntityCollection *>(entity);
                REQUIRE(fill != nullptr);
                if (fill->role() != erBridgeInfill)
                    volumes[{ layer->print_z, fill->role(), fill->no_sort }] += fill->total_volume();
            }
        return volumes;
    };
    const auto unchanged = other_fills(bridge_fill_config("rectilinear"));
    REQUIRE(! unchanged.empty());
    CHECK(other_fills(bridge_fill_config("contourconcentric")) == unchanged);
    CHECK(other_fills(bridge_fill_config("spiralinset", "outward")) == unchanged);
    CHECK(other_fills(bridge_fill_config("rectilinear", "default", true)) == unchanged);
    CHECK(other_fills(bridge_fill_config("onewayrectilinear")) == unchanged);
}

TEST_CASE("Every line of a wave lies beside what was printed before it", "[Bridge]")
{
    const char  *pattern = GENERATE("wave", "wavezigzag");
    const char  *shape   = GENERATE("cantilever", "frame", "frame with a hole", "cap");
    const double density = GENERATE(100., 125.);
    CAPTURE(pattern, shape, density);

    DynamicPrintConfig config = bridge_fill_config(pattern);
    config.set_deserialize_strict({ { "bridge_density", density } });
    Print print;
    Model model;
    if (std::string(shape) == "cantilever")
        cantilever(print, model, config);
    else if (std::string(shape) == "cap")
        cap_on_a_post(print, config);
    else
        roofed_frame(print, config, std::string(shape) != "frame");
    const LayerRegion *deck = roof_region(print);
    REQUIRE(deck != nullptr);
    // Lines as thick as the fork's, at their distance.
    const double width   = 1.09 * 0.4;
    const double spacing = 0.35 / (0.01 * density);

    Lines       printed;
    Polygons    covered;
    double      farthest = 0.;
    const auto &below    = deck->layer()->lower_layer->lslices;
    for_each_extrusion_path(deck->fills, [&](const ExtrusionPath &path) {
        if (path.role() != erBridgeInfill)
            return;
        CHECK_THAT(path.width, Catch::Matchers::WithinAbs(width, 0.001));
        CHECK_THAT(path.mm3_per_mm, Catch::Matchers::WithinAbs(0.15, 0.002));
        const AABBTreeLines::LinesDistancer<Line> before(printed);
        for (const Line &line : path.polyline.to_polyline().lines()) {
            // A zigzag goes on from the line it has just printed.
            const bool joined = std::string(pattern) == "wavezigzag";
            for (const Point &point : { line.a, line.midpoint(), line.b })
                if (! joined && std::none_of(below.begin(), below.end(), [&point](const ExPolygon &slice) { return slice.contains(point); }))
                    farthest = std::max(farthest, printed.empty() ? 1e3 : unscale<double>(before.distance_from_lines<false>(point)));
        }
        append(printed, path.polyline.to_polyline().lines());
        path.polygons_covered_by_width(covered, 0.f);
    });
    REQUIRE(printed.size() > 20);
    CHECK(farthest < 1.1 * spacing);

    // They fill the bridge.
    ExPolygons bridge;
    for (const Surface &surface : deck->fill_surfaces.surfaces)
        if (surface.surface_type == stBottomBridge)
            bridge.emplace_back(surface.expolygon);
    CHECK(area(diff_ex(bridge, union_(covered))) < 0.03 * area(bridge));
}

TEST_CASE("The bridge pattern depends on whether a bridge is held from both sides", "[Bridge]")
{
    const auto [shape, pattern, cantilever_pattern, supports, waves] = GENERATE(table<const char *, const char *, const char *, bool, bool>({
        { "frame",             "auto",        "rectilinear", false, false },
        { "cantilever",        "auto",        "rectilinear", false, true },
        // A hole in the middle, whose walls hang in the air.
        { "frame with a hole", "auto",        "rectilinear", false, true },
        { "cantilever",        "auto",        "rectilinear", true,  false },
        { "frame",             "rectilinear", "wave",        false, false },
        { "cantilever",        "rectilinear", "wave",        false, true },
        { "cantilever",        "rectilinear", "auto",        false, true },
        { "cantilever",        "rectilinear", "auto",        true,  false },
        { "cantilever",        "wave",        "rectilinear", false, false },
        { "frame",             "wave",        "rectilinear", false, true },
        { "cantilever",        "rectilinear", "rectilinear", false, false },
        { "cantilever",        "rectilinear", "same",        false, false },
        { "cantilever",        "wave",        "same",        false, true },
    }));
    CAPTURE(shape, pattern, cantilever_pattern, supports);

    DynamicPrintConfig config;
    config.set_deserialize_strict({ { "bridge_pattern", pattern }, { "cantilever_bridge_pattern", cantilever_pattern }, { "enable_support", supports } });
    Print print;
    Model model;
    if (std::string(shape) == "cantilever")
        cantilever(print, model, config);
    else
        roofed_frame(print, config, std::string(shape) != "frame");
    const LayerRegion *deck = roof_region(print);
    REQUIRE(deck != nullptr);
    const auto [wave_lines, other_lines] = wave_and_other_lines(*deck);
    CHECK((wave_lines > 100.) == waves);
    CHECK((other_lines > 100.) == ! waves);
}

TEST_CASE("The strips beside a counterbored hole print as straight lines", "[Bridge]")
{
    const float hole_radius = GENERATE(2.5f, 2.7f);
    CAPTURE(hole_radius);

    Print print;
    partially_bridged_nut_trap(print, hole_radius, bridge_fill_config("auto"));
    const LayerRegion *roof = roof_region(print);
    REQUIRE(roof != nullptr);
    const auto [wave_lines, other_lines] = wave_and_other_lines(*roof);
    CHECK(wave_lines == 0.);
    CHECK(other_lines > 50.);
}

TEST_CASE("The loops of the strips beside a counterbored hole start where they are held", "[Bridge]")
{
    const char *pattern     = GENERATE("contourconcentric", "spiralinset");
    const float hole_radius = GENERATE(2.3f, 2.5f, 2.7f);
    CAPTURE(pattern, hole_radius);

    Print print;
    partially_bridged_nut_trap(print, hole_radius, bridge_fill_config(pattern));
    const LayerRegion *roof = roof_region(print);
    REQUIRE(roof != nullptr);
    const AABBTreeLines::LinesDistancer<Line> support{ to_lines(roof->layer()->lower_layer->lslices) };
    auto from_support = [&support](const Point &point) { return std::max(0., unscale<double>(support.distance_from_lines<true>(point))); };
    size_t loops = 0;
    for (const ExtrusionEntity *fill : roof->fills.entities)
        if (fill->role() == erBridgeInfill)
            for (const ExtrusionEntity *entity : dynamic_cast<const ExtrusionEntityCollection&>(*fill).entities) {
                const Points points = entity->as_polyline().points;
                // The short lines in the middle of a strip are no loops.
                if (unscale<double>(entity->length()) < 10.)
                    continue;
                double nearest = std::numeric_limits<double>::max();
                for (const Point &point : points)
                    nearest = std::min(nearest, from_support(point));
                CHECK(from_support(points.front()) < nearest + 0.3);
                ++ loops;
            }
    CHECK(loops >= 2);
}

TEST_CASE("Partially bridged counterbore holes warn about loops", "[Bridge]")
{
    const auto [pattern, counterbore, warns] = GENERATE(table<const char *, const char *, bool>({
        { "contourconcentric", "partiallybridge",  true },
        { "spiralinset",       "partiallybridge",  true },
        { "rectilinear",       "partiallybridge",  false },
        { "auto",              "partiallybridge",  false },
        { "contourconcentric", "none",             false },
        { "contourconcentric", "sacrificiallayer", false },
    }));
    CAPTURE(pattern, counterbore);

    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    // The default config fails validation on relative extrusion without a G92 E0 at each layer.
    config.set_deserialize_strict({ { "use_relative_e_distances", 0 }, { "bridge_pattern", pattern }, { "counterbore_hole_bridging", counterbore } });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    std::vector<StringObjectException> warnings;
    REQUIRE(print.validate(&warnings).string == "");
    CHECK(std::any_of(warnings.begin(), warnings.end(), [](const StringObjectException &warning) { return warning.opt_key == "bridge_pattern"; }) == warns);
}

TEST_CASE("Waves are round unless Thick wave bridges is off", "[Bridge]")
{
    const auto [thick_waves, thick_bridges, height] = GENERATE(table<bool, bool, float>({
        { true,  false, 0.436f },
        { true,  true,  0.436f },
        { false, false, 0.2f },
        { false, true,  0.4f },
    }));
    CAPTURE(thick_waves, thick_bridges);

    DynamicPrintConfig config = bridge_fill_config("wave");
    config.set_deserialize_strict({ { "thick_wave_bridges", thick_waves }, { "thick_bridges", thick_bridges } });
    Print print;
    Model model;
    cantilever(print, model, config);
    const LayerRegion *deck = roof_region(print);
    REQUIRE(deck != nullptr);
    const float expected = height;
    double      length   = 0.;
    for_each_extrusion_path(deck->fills, [&](const ExtrusionPath &path) {
        if (path.role() != erBridgeInfill)
            return;
        CHECK_THAT(path.height, Catch::Matchers::WithinAbs(expected, 0.005));
        length += unscale<double>(path.length());
    });
    CHECK(length > 500.);
}

TEST_CASE("A bridge that lies on another one is not printed as waves", "[Bridge]")
{
    const char *pattern = GENERATE("auto", "wave");
    CAPTURE(pattern);

    DynamicPrintConfig config = bridge_fill_config(pattern);
    config.set_deserialize_strict({ { "enable_extra_bridge_layer", "external_bridge_only" } });
    Print print;
    Model model;
    cantilever(print, model, config);
    const LayerRegion *deck = roof_region(print);
    REQUIRE(deck != nullptr);
    CHECK(wave_and_other_lines(*deck).first > 100.);
    const auto [wave_lines, other_lines] = wave_and_other_lines(*deck->layer()->upper_layer->regions().front());
    CHECK(wave_lines == 0.);
    CHECK(other_lines > 100.);
}

TEST_CASE("Waves print before the walls that hold on to them", "[Bridge]")
{
    const char *pattern = GENERATE("rectilinear", "auto", "wave", "wavezigzag");
    CAPTURE(pattern);

    Print print;
    Model model;
    cantilever(print, model, bridge_fill_config(pattern));
    const std::string gcode_text = gcode(print);
    const size_t layer = gcode_text.find(";Z:5.2\n");
    REQUIRE(layer != std::string::npos);
    const size_t bridge = gcode_text.find(";TYPE:Bridge", layer);
    const size_t wall   = std::min(gcode_text.find(";TYPE:Outer wall", layer), gcode_text.find(";TYPE:Inner wall", layer));
    REQUIRE(bridge != std::string::npos);
    REQUIRE(wall != std::string::npos);
    CHECK((bridge < wall) == (std::string(pattern) != "rectilinear"));
}

TEST_CASE("Waves print at their share of the external bridge speed", "[Bridge]")
{
    const bool volumetric = GENERATE(false, true);
    CAPTURE(volumetric);

    // Feed rate of the first bridge line of the layer in the air, in mm/s.
    auto bridge_speed = [volumetric](const char *pattern, const char *wave_speed) {
        DynamicPrintConfig config = bridge_fill_config(pattern);
        config.set_deserialize_strict({ { "bridge_speed", 40 }, { "wave_bridge_speed", wave_speed },
                                        { "enable_volumetric_speeds", volumetric }, { "bridge_volumetric_flow", "3" },
                                        { "filament_max_volumetric_speed", 20 },
                                        { "slow_down_for_layer_cooling", 0 }, { "slow_down_layers", 0 } });
        Print print;
        Model model;
        cantilever(print, model, config);
        const std::string text   = gcode(print);
        const size_t      layer  = text.find(";Z:5.2\n");
        REQUIRE(layer != std::string::npos);
        const size_t      bridge = text.find(";TYPE:Bridge", layer);
        REQUIRE(bridge != std::string::npos);
        const size_t      feed   = text.find("\nG1 F", bridge);
        REQUIRE(feed != std::string::npos);
        return std::stod(text.substr(feed + 5)) / 60.;
    };
    const double full = bridge_speed("wave", "100%");
    CHECK_THAT(bridge_speed("wave", "50%"), Catch::Matchers::WithinRel(0.5 * full, 0.01));
    CHECK_THAT(bridge_speed("wave", "2"), Catch::Matchers::WithinAbs(2., 0.01));
    if (! volumetric) {
        CHECK_THAT(full, Catch::Matchers::WithinAbs(40., 0.01));
        CHECK_THAT(bridge_speed("rectilinear", "50%"), Catch::Matchers::WithinAbs(40., 0.01));
    }
}

TEST_CASE("The waves of a straight ledge are straight lines", "[Bridge]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    DynamicPrintConfig config = bridge_fill_config("wave");
    config.set_deserialize_strict({ { "wall_generator", wall_generator } });
    Print print;
    Model model;
    cantilever(print, model, config);
    const LayerRegion *deck = roof_region(print);
    REQUIRE(deck != nullptr);
    // The ledge reaches out along X, so its lines run along Y, from wall to wall.
    size_t lines = 0;
    for_each_extrusion_path(deck->fills, [&lines](const ExtrusionPath &path) {
        if (path.role() != erBridgeInfill)
            return;
        const BoundingBox box = get_extents(path.polyline.to_polyline());
        CHECK(unscale<double>(box.size().x()) < 0.02);
        CHECK(unscale<double>(box.size().y()) > 17.);
        ++ lines;
    });
    CHECK(lines > 50);
}

TEST_CASE("Retractions do not wipe over bridge lines that print one by one", "[Bridge]")
{
    const char *pattern = GENERATE("wave", "onewayrectilinear");
    CAPTURE(pattern);

    DynamicPrintConfig config = bridge_fill_config(pattern);
    config.set_deserialize_strict({ { "wipe", "1" }, { "wipe_distance", "2" }, { "retraction_length", "0.8" }, { "retraction_minimum_travel", "1" },
                                    { "reduce_infill_retraction", 0 } });
    Print print;
    Model model;
    cantilever(print, model, config);
    const std::string text   = gcode(print);
    const size_t      layer  = text.find(";Z:5.2\n");
    REQUIRE(layer != std::string::npos);
    const size_t      bridge = text.find(";TYPE:Bridge", layer);
    REQUIRE(bridge != std::string::npos);
    const std::string lines  = text.substr(bridge, text.find(";TYPE:", bridge + 1) - bridge);
    // The lines retract, and the rest of the print wipes.
    CHECK(lines.find("G1 E-") != std::string::npos);
    CHECK(lines.find("WIPE_START") == std::string::npos);
    CHECK(text.find("WIPE_START") != std::string::npos);
}

TEST_CASE("Bridges start from walls thinner than those of their layer", "[Bridge]")
{
    // The walls of the roof or the ledge reach past the wall below, so the bridge itself does not touch it.
    const auto [thickness, wall_loops] = GENERATE(table<float, int>({ { 0.45f, 2 }, { 0.8f, 2 }, { 1.f, 3 }, { 1.2f, 3 } }));
    const bool closed_box = GENERATE(false, true);
    CAPTURE(thickness, wall_loops, closed_box);

    TriangleMesh mesh = make_cube(thickness, 20., 5.);
    if (closed_box) {
        TriangleMesh opposite = make_cube(thickness, 20., 5.);
        opposite.translate(20.f - thickness, 0.f, 0.f);
        mesh.merge(opposite);
        for (const float y : { 0.f, 20.f - thickness }) {
            TriangleMesh side = make_cube(20., thickness, 5.);
            side.translate(0.f, y, 0.f);
            mesh.merge(side);
        }
    }
    TriangleMesh deck = make_cube(20., 20., 2.);
    deck.translate(0.f, 0.f, 5.f);
    mesh.merge(deck);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "layer_height", 0.2 }, { "initial_layer_print_height", 0.2 }, { "wall_loops", wall_loops }, { "enable_support", false },
                                    { "inner_wall_line_width", 0.45 }, { "outer_wall_line_width", 0.42 }, { "bridge_pattern", "auto" } });
    Print print;
    init_and_process_print({ mesh }, print, config);
    const LayerRegion *layer_region = roof_region(print);
    REQUIRE(layer_region != nullptr);
    const auto [wave_lines, other_lines] = wave_and_other_lines(*layer_region);
    if (closed_box) {
        CHECK(wave_lines == 0.);
        CHECK(other_lines > 500.);
        return;
    }
    CHECK(wave_lines > 500.);
    CHECK(other_lines == 0.);
    // The first wave lies beside the wall, not at the free edge.
    const ExtrusionPath *first = nullptr;
    for_each_extrusion_path(layer_region->fills, [&first](const ExtrusionPath &path) {
        if (first == nullptr && path.role() == erBridgeInfill)
            first = &path;
    });
    REQUIRE(first != nullptr);
    const BoundingBox support = get_extents(layer_region->layer()->lower_layer->lslices);
    CHECK(unscale<double>(get_extents(first->polyline.to_polyline()).max.x() - support.max.x()) < 1.);
}

TEST_CASE("One-way Rectilinear starts a cantilever bridge where it is held", "[Bridge]")
{
    const float deck_position = GENERATE(0.f, -20.f);
    CAPTURE(deck_position);

    TriangleMesh mesh = make_cube(10., 20., 5.);
    TriangleMesh deck = make_cube(30., 20., 2.);
    deck.translate(deck_position, 0.f, 5.f);
    mesh.merge(deck);
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "layer_height", 0.2 }, { "initial_layer_print_height", 0.2 }, { "enable_support", false }, { "bridge_angle", 180 } });
    config.apply(bridge_fill_config("onewayrectilinear"));
    Print print;
    init_and_process_print({ mesh }, print, config);
    const LayerRegion *layer_region = roof_region(print);
    REQUIRE(layer_region != nullptr);
    const BoundingBox support = get_extents(layer_region->layer()->lower_layer->lslices);
    size_t lines = 0;
    for_each_extrusion_path(layer_region->fills, [&](const ExtrusionPath &path) {
        if (path.role() != erBridgeInfill)
            return;
        CHECK(support.contains(path.first_point()));
        CHECK_FALSE(support.contains(path.last_point()));
        ++ lines;
    });
    CHECK(lines > 30);
}

TEST_CASE("Auto follows the supports when they are turned on or off", "[Bridge]")
{
    const bool supports = GENERATE(false, true);
    CAPTURE(supports);

    DynamicPrintConfig config = bridge_fill_config("auto");
    config.set_deserialize_strict({ { "enable_support", ! supports } });
    Print print;
    Model model;
    config = cantilever(print, model, config);
    config.set_deserialize_strict({ { "enable_support", supports } });
    print.apply(model, config);
    print.process();
    const LayerRegion *deck = roof_region(print);
    REQUIRE(deck != nullptr);
    const auto [wave_lines, other_lines] = wave_and_other_lines(*deck);
    CHECK((wave_lines > 100.) == ! supports);
    CHECK((other_lines > 100.) == supports);
}

TEST_CASE("Extra perimeters on overhangs leave what a bridge can span to the bridge", "[Bridge]")
{
    // The walls of the deck reach past most of these supports, or leave only a sliver of them below its infill.
    const auto [shape, thickness, wall_loops, bridged] = GENERATE(table<const char *, float, int, bool>({
        { "two walls",             0.8f, 3, true },
        { "two walls",             1.2f, 2, true },
        { "two walls",             1.2f, 3, true },
        { "two walls",             1.6f, 5, true },
        { "two walls",             10.f, 2, true },
        // A hole in the middle of the deck.
        { "two walls with a hole", 1.2f, 2, true },
        { "two walls with a hole", 10.f, 2, true },
        // A shelf in a corner, where most lines would end in the air, and a ledge.
        { "corner",                1.2f, 3, false },
        { "corner",                10.f, 2, false },
        { "small corner",          1.2f, 3, false },
        { "small corner",          10.f, 3, false },
        { "ledge",                 1.2f, 3, false },
        { "ledge",                 10.f, 2, false },
        { "short ledge",           10.f, 5, false },
        // A separate rib just past the free edge of a long ledge does not hold it.
        { "ledge beside a rib",    10.f, 2, false },
        { "ledge beside a rib",    10.f, 3, false },
        // Nor does a rib that joins it at one end only, across the slot between them. The infill comes close to the slot,
        // as this one prints with one wall on its bottom surfaces.
        { "ledge joined to a rib", 10.f, 2, false },
        { "ledge joined to a rib", 10.f, 3, false },
    }));
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(shape, thickness, wall_loops, wall_generator);

    TriangleMesh mesh;
    auto add_box = [&mesh](float x, float y, float z, float size_x, float size_y, float size_z) {
        TriangleMesh box = make_cube(size_x, size_y, size_z);
        box.translate(x, y, z);
        mesh.merge(box);
    };
    const std::string name = shape;
    if (name == "two walls" || name == "two walls with a hole") {
        const float gap = 10.f, length = 2.f * thickness + gap;
        add_box(0.f, 0.f, 0.f, thickness, 20.f, 5.f);
        add_box(thickness + gap, 0.f, 0.f, thickness, 20.f, 5.f);
        if (name == "two walls")
            add_box(0.f, 0.f, 5.f, length, 20.f, 1.f);
        else {
            add_box(0.f, 0.f, 5.f, length, 8.f, 1.f);
            add_box(0.f, 12.f, 5.f, length, 8.f, 1.f);
            add_box(0.f, 8.f, 5.f, thickness + 3.f, 4.f, 1.f);
            add_box(thickness + 7.f, 8.f, 5.f, thickness + 3.f, 4.f, 1.f);
        }
    } else if (name == "corner" || name == "small corner") {
        const float side = thickness + (name == "corner" ? 15.f : 5.f);
        add_box(0.f, 0.f, 0.f, thickness, side, 5.f);
        add_box(0.f, 0.f, 0.f, side, thickness, 5.f);
        add_box(0.f, 0.f, 5.f, side, side, 1.f);
    } else if (name == "ledge beside a rib" || name == "ledge joined to a rib") {
        const bool joined = name == "ledge joined to a rib";
        add_box(0.f, 0.f, 0.f, thickness, 40.f, 5.f);
        add_box(0.f, 0.f, 5.f, thickness + 5.f, 40.f, 1.f);
        add_box(thickness + 5.3f, 0.f, 0.f, 2.f, 40.f, joined ? 6.f : 5.f);
        if (joined)
            add_box(thickness + 4.f, 0.f, 5.f, 2.f, 1.5f, 1.f);
    } else {
        add_box(0.f, 0.f, 0.f, thickness, 20.f, 5.f);
        add_box(0.f, 0.f, 5.f, thickness + (name == "ledge" ? 15.f : 3.f), 20.f, 1.f);
    }
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "layer_height",                  0.2 },
        { "initial_layer_print_height",    0.2 },
        { "wall_loops",                    wall_loops },
        { "wall_generator",                wall_generator },
        { "outer_wall_line_width",         0.42 },
        { "inner_wall_line_width",         0.45 },
        { "detect_overhang_wall",          true },
        { "extra_perimeters_on_overhangs", true },
        { "only_one_wall_bottom",          name == "ledge joined to a rib" },
        { "enable_support",                false },
    });
    Print print;
    init_and_process_print({ mesh }, print, config);
    const LayerRegion *deck = roof_region(print);
    REQUIRE(deck != nullptr);
    double bridge_lines = 0.;
    for_each_extrusion_path(deck->fills, [&bridge_lines](const ExtrusionPath &path) {
        if (path.role() == erBridgeInfill)
            bridge_lines += unscale<double>(path.length());
    });
    if (bridged)
        CHECK(bridge_lines > 100.);
    else
        CHECK(bridge_lines == 0.);
}

TEST_CASE("Bridge anchor walls extend a bridge over that many walls of the layer below", "[Bridge]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    // Two 10x20x6mm pillars 10mm apart, bridged at z=[5,9] by a 30x20mm deck over both of them, all in one object. The
    // deck is bridged across the gap on its first layer (print_z 5.2), with the pillars around it filled sparsely beyond
    // their vertical shells: the deck is thick enough for its top shells not to reach down to it.
    DynamicPrintConfig config = multifilament_config(1, {
        { "wall_generator",             wall_generator },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "wall_loops",                 3 },
        { "sparse_infill_density",      "15%" },
        { "bottom_shell_layers",        3 },
        { "top_shell_layers",           3 },
        { "top_shell_thickness",        0 },
        { "outer_wall_line_width",      0.42 },
        { "inner_wall_line_width",      0.45 },
        { "enable_support",             false },
    });

    // The shortest reach of the bridge lines past the gap, on either side, measured to the edge of the extrusion.
    const auto shortest_anchor = [&config](int anchor_walls, double &perimeter_spacing, double &anchor_expected) {
        config.set_deserialize_strict("bridge_anchor_walls", std::to_string(anchor_walls));
        TriangleMesh mesh = make_cube(10., 20., 6.);
        TriangleMesh far_pillar = make_cube(10., 20., 6.);
        far_pillar.translate(20.f, 0.f, 0.f);
        mesh.merge(far_pillar);
        TriangleMesh deck = make_cube(30., 20., 4.);
        deck.translate(0.f, 0.f, 5.f);
        mesh.merge(deck);
        Print print;
        Model model;
        init_print({ mesh }, print, model, config);
        print.process();
        const Layer *layer = nullptr;
        for (const Layer *l : print.objects().front()->layers())
            if (std::abs(l->print_z - 5.2) < EPSILON)
                layer = l;
        REQUIRE(layer != nullptr);
        REQUIRE(! layer->regions().empty());
        const LayerRegion *layerm = layer->regions().front();
        perimeter_spacing = layerm->flow(frPerimeter).spacing();
        anchor_expected   = layerm->flow(frExternalPerimeter).spacing() + perimeter_spacing * (anchor_walls - 1);
        const BoundingBox gap = get_extents(diff_ex(layer->lslices, layer->lower_layer->lslices));
        double shortest = std::numeric_limits<double>::max();
        size_t anchored = 0;
        for (const LayerRegion *region : layer->regions())
            for_each_extrusion_path(region->fills, [&](const ExtrusionPath &path) {
                if (path.role() != erBridgeInfill)
                    return;
                for (const Line &line : path.polyline.to_polyline().lines()) {
                    // Only the lines across the gap, away from the walls along the outline.
                    if (std::abs(line.b.x() - line.a.x()) < gap.size().x() ||
                        std::abs(line.a.y() - gap.center().y()) > gap.size().y() / 2 - scaled(3.))
                        continue;
                    shortest = std::min(shortest, unscale<double>(gap.min.x() - std::min(line.a.x(), line.b.x())) + path.width / 2.);
                    shortest = std::min(shortest, unscale<double>(std::max(line.a.x(), line.b.x()) - gap.max.x()) + path.width / 2.);
                    ++ anchored;
                }
            });
        REQUIRE(anchored > 10);
        return shortest;
    };

    double perimeter_spacing = 0.;
    double anchor_expected   = 0.;
    const double default_anchor = shortest_anchor(0, perimeter_spacing, anchor_expected);
    const double long_anchor    = shortest_anchor(6, perimeter_spacing, anchor_expected);
    CAPTURE(default_anchor, long_anchor, anchor_expected);
    // By default the bridge reaches over the vertical shell of the pillars next to the gap and about one wall into the
    // sparse infill beyond it.
    CHECK(default_anchor < 0.75 * anchor_expected);
    // With 6 anchor walls it reaches farther, over 6 walls of the pillars.
    CHECK(long_anchor > 0.75 * anchor_expected);
    CHECK(long_anchor > default_anchor + perimeter_spacing);
}

TEST_CASE("Bridge anchor walls extend the sacrificial bridge of a counterbore hole", "[Bridge]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    DynamicPrintConfig config = multifilament_config(1, {
        { "wall_generator",             wall_generator },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "wall_loops",                 4 },
        { "sparse_infill_density",      "15%" },
        { "outer_wall_line_width",      0.42 },
        { "inner_wall_line_width",      0.45 },
        { "counterbore_hole_bridging",  "sacrificiallayer" },
        { "enable_support",             false },
    });

    // A 30x30x6mm block with a square counterbore: a 12x12mm pocket at z=[0,3], continued by a 5x5mm hole at z=[3,6].
    // Both are built of four bars around the opening. The first layer of the upper part (print_z 3.2) is the sacrificial
    // bridge over the pocket.
    const auto frame = [](double size, double opening, double z, double height) {
        const double bar = (size - opening) / 2.;
        TriangleMesh mesh = make_cube(size, bar, height);
        TriangleMesh other = make_cube(size, bar, height);
        other.translate(0.f, float(size - bar), 0.f);
        mesh.merge(other);
        other = make_cube(bar, opening, height);
        other.translate(0.f, float(bar), 0.f);
        mesh.merge(other);
        other = make_cube(bar, opening, height);
        other.translate(float(size - bar), float(bar), 0.f);
        mesh.merge(other);
        mesh.translate(0.f, 0.f, float(z));
        return mesh;
    };

    // The width of the bridge lines extruded on the sacrificial layer, along x (between the centers of the end lines).
    const auto bridge_width = [&config, &frame](int anchor_walls, double &anchor_expected) {
        config.set_deserialize_strict("bridge_anchor_walls", std::to_string(anchor_walls));
        TriangleMesh mesh = frame(30., 12., 0., 3.);
        mesh.merge(frame(30., 5., 3., 3.));
        Print print;
        Model model;
        init_print({ mesh }, print, model, config);
        print.process();
        const Layer *layer = nullptr;
        for (const Layer *l : print.objects().front()->layers())
            if (std::abs(l->print_z - 3.2) < EPSILON)
                layer = l;
        REQUIRE(layer != nullptr);
        REQUIRE(! layer->regions().empty());
        const LayerRegion *layerm = layer->regions().front();
        anchor_expected = layerm->flow(frExternalPerimeter).spacing() + layerm->flow(frPerimeter).spacing() * (anchor_walls - 1);
        BoundingBox bbox;
        for (const LayerRegion *region : layer->regions())
            for_each_extrusion_path(region->fills, [&bbox](const ExtrusionPath &path) {
                if (path.role() == erBridgeInfill)
                    bbox.merge(BoundingBox(path.polyline.to_polyline().points));
            });
        REQUIRE(bbox.defined);
        return unscale<double>(bbox.size().x());
    };

    double anchor_expected = 0.;
    const double default_width = bridge_width(0, anchor_expected);
    const double long_width    = bridge_width(4, anchor_expected);
    CAPTURE(default_width, long_width, anchor_expected);
    // The bridge spans the 12mm pocket. With 4 anchor walls it reaches on both sides over the walls of the pocket, which
    // are more than one wall farther than by default.
    CHECK(default_width > 11.);
    CHECK(long_width > 12. + 2. * 0.75 * anchor_expected);
    CHECK(long_width > default_width + 2. * 0.45);

    // However long, the anchor stays inside the 4 walls along the outline of the 30mm block and never replaces them.
    const double longest_width = bridge_width(20, anchor_expected);
    CAPTURE(longest_width);
    CHECK(longest_width > long_width);
    CHECK(longest_width < 30. - 2. * (0.42 + 3 * 0.4) + 2. * 0.45);
}

TEST_CASE("Bridge anchor walls print the anchor of a thick bridge at the layer height", "[Bridge]")
{
    // The pillars and the deck of the test above, bridged with thick bridges.
    DynamicPrintConfig config = multifilament_config(1, {
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "wall_loops",                 3 },
        { "sparse_infill_density",      "15%" },
        { "top_shell_layers",           3 },
        { "top_shell_thickness",        0 },
        { "thick_bridges",              true },
        { "enable_support",             false },
    });

    // The heights of all the bridge paths, of those over the gap (grown by about a line width) and of those over the
    // pillars (outside of the gap shrunk by about a line width).
    const auto bridge_heights = [&config](int anchor_walls, std::vector<float> &all, std::vector<float> &over_gap, std::vector<float> &over_pillars) {
        config.set_deserialize_strict("bridge_anchor_walls", std::to_string(anchor_walls));
        TriangleMesh mesh = make_cube(10., 20., 6.);
        TriangleMesh far_pillar = make_cube(10., 20., 6.);
        far_pillar.translate(20.f, 0.f, 0.f);
        mesh.merge(far_pillar);
        TriangleMesh deck = make_cube(30., 20., 4.);
        deck.translate(0.f, 0.f, 5.f);
        mesh.merge(deck);
        Print print;
        Model model;
        init_print({ mesh }, print, model, config);
        print.process();
        const Layer *layer = nullptr;
        for (const Layer *l : print.objects().front()->layers())
            if (std::abs(l->print_z - 5.2) < EPSILON)
                layer = l;
        REQUIRE(layer != nullptr);
        const ExPolygons gap        = diff_ex(layer->lslices, layer->lower_layer->lslices);
        const ExPolygons inner_gap  = offset_ex(gap, -scaled<float>(0.5));
        const ExPolygons outer_gap  = offset_ex(gap, scaled<float>(0.5));
        for (const LayerRegion *region : layer->regions())
            for_each_extrusion_path(region->fills, [&](const ExtrusionPath &path) {
                if (path.role() != erBridgeInfill)
                    return;
                const Polyline polyline = path.polyline.to_polyline();
                all.push_back(path.height);
                if (diff_pl(Polylines{ polyline }, outer_gap).empty())
                    over_gap.push_back(path.height);
                else if (intersection_pl(Polylines{ polyline }, inner_gap).empty())
                    over_pillars.push_back(path.height);
            });
    };

    std::vector<float> all, over_gap, over_pillars;
    // By default the whole thick bridge is as high as the nozzle diameter, its anchor too.
    bridge_heights(0, all, over_gap, over_pillars);
    REQUIRE(! all.empty());
    for (float height : all)
        CHECK(std::abs(height - 0.4f) < 0.001f);

    // With anchor walls, the part over the pillars is printed at the layer height, the part over the gap as before.
    all.clear();
    over_gap.clear();
    over_pillars.clear();
    bridge_heights(6, all, over_gap, over_pillars);
    REQUIRE(! over_gap.empty());
    REQUIRE(! over_pillars.empty());
    for (float height : over_gap)
        CHECK(std::abs(height - 0.4f) < 0.001f);
    for (float height : over_pillars)
        CHECK(std::abs(height - 0.2f) < 0.001f);
}
