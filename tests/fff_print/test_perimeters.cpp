#include <catch2/catch_all.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/matchers/catch_matchers.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>
#include "libslic3r/ExtrusionEntity.hpp"
#include "libslic3r/ExtrusionEntityCollection.hpp"
#include "libslic3r/Flow.hpp"
#include "libslic3r/Layer.hpp"
#include "libslic3r/Print.hpp"
#include "libslic3r/GCodeReader.hpp"
#include "libslic3r/Model.hpp"
#include "libslic3r/TriangleMesh.hpp"

#include <algorithm>
#include <cmath>
#include "libslic3r/PrintConfig.hpp"
#include <cstddef>
#include "libslic3r/libslic3r.h"
#include "libslic3r/BoundingBox.hpp"
#include "libslic3r/ClipperUtils.hpp"
#include "libslic3r/Config.hpp"
#include "libslic3r/ExPolygon.hpp"
#include "libslic3r/Line.hpp"
#include "libslic3r/Point.hpp"
#include "libslic3r/Polygon.hpp"
#include "libslic3r/Polyline.hpp"
#include "libslic3r/Surface.hpp"
#include "libslic3r/SurfaceCollection.hpp"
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

// The layer at this Z is the last one of the base, so its top surface is the ledge.
const double ledge_z = 5.0;

// The first layer, at initial_layer_print_height.
const double first_layer_z = 0.2;

// TestMesh::step scaled 3x in X/Y: a 60x60x5 base carrying a 54x54 column up to z=10, leaving a 3mm
// top ledge around a feature that keeps rising. That is the geometry both only_one_wall_top and the
// top surface expansion act on. The ledge has to stay wider than the wall band plus two top-infill
// lines, or the expansion discards it as a sliver and the tests below assert nothing.
TriangleMesh step_with_ledge()
{
    TriangleMesh m = Slic3r::Test::mesh(TestMesh::step);
    m.scale(Vec3f(3.f, 3.f, 1.f));
    return m;
}

// Every setting the assertions depend on, so none of them rests on a default.
DynamicPrintConfig base_config(const char *wall_generator)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "wall_generator",             wall_generator },
        { "layer_height",               0.2 },  // puts a layer boundary exactly on ledge_z
        { "initial_layer_print_height", 0.2 },
        { "wall_loops",                 3 },
        { "sparse_infill_density",      "15%" },
        { "top_shell_layers",           3 },
        { "bottom_shell_layers",        3 },
        { "top_surface_density",        "100%" },
        { "top_surface_expansion",      0.0 },
        { "only_one_wall_top",          false },
        { "only_one_wall_first_layer",  false },
        // Do not let the one-wall threshold discard the 3mm ledge before the feature sees it.
        { "min_width_top_surface",      0.0 },
    });
    return config;
}

double collection_length(const ExtrusionEntityCollection &coll)
{
    double len = 0.;
    for (const ExtrusionEntity *entity : coll.flatten().entities)
        if (! entity->is_collection())
            len += entity->length();
    return len;
}

// Extruded length per layer. Two slices are compared through this rather than through their G-code,
// because the G-code carries a config block that differs whenever any setting differs.
struct SliceLengths {
    std::vector<double> perimeters;
    std::vector<double> fills;
};

SliceLengths slice_lengths(const Print &print)
{
    SliceLengths out;
    for (const Layer *layer : print.objects().front()->layers()) {
        double perimeters = 0., fills = 0.;
        for (const LayerRegion *region : layer->regions()) {
            perimeters += collection_length(region->perimeters);
            fills      += collection_length(region->fills);
        }
        out.perimeters.push_back(perimeters);
        out.fills.push_back(fills);
    }
    return out;
}

double perimeter_length_at(const Print &print, double print_z)
{
    for (const Layer *layer : print.objects().front()->layers())
        if (std::abs(layer->print_z - print_z) < 1e-4) {
            double len = 0.;
            for (const LayerRegion *region : layer->regions())
                len += collection_length(region->perimeters);
            return len;
        }
    return 0.;
}

// Largest per-layer difference between two series; a negative result means they are not comparable.
double max_difference(const std::vector<double> &a, const std::vector<double> &b)
{
    if (a.size() != b.size() || a.empty())
        return -1.;
    double worst = 0.;
    for (size_t i = 0; i < a.size(); ++ i)
        worst = std::max(worst, std::abs(a[i] - b[i]));
    return worst;
}

} // namespace

// Overhang walls print at the bridge and overhang speeds, so regions that differ in them can't share their walls.
TEST_CASE("Regions with different overhang wall speeds get walls of their own", "[Perimeters]")
{
    const std::string option = GENERATE(as<std::string>{}, "bridge_speed", "bridge_volumetric_flow", "enable_overhang_speed",
                                        "overhang_2_4_speed", "slowdown_for_curled_perimeters");
    CAPTURE(option);
    Print print;
    Model model;
    init_print({ cube(20) }, print, model);
    const PrintRegionConfig &config = print.objects().front()->printing_region(0).config();
    PrintRegionConfig changed = config;
    if (option == "bridge_speed")
        for (double &value : changed.bridge_speed.values)
            value += 10.;
    else if (option == "bridge_volumetric_flow")
        for (FloatOrPercent &value : changed.bridge_volumetric_flow.values)
            value.value += 10.;
    else if (option == "enable_overhang_speed")
        for (unsigned char &value : changed.enable_overhang_speed.values)
            value = ! value;
    else if (option == "overhang_2_4_speed")
        for (FloatOrPercent &value : changed.overhang_2_4_speed.values)
            value.value += 10.;
    else
        for (unsigned char &value : changed.slowdown_for_curled_perimeters.values)
            value = ! value;
    CHECK(Layer::is_perimeter_compatible(print, PrintRegion(config), PrintRegion(config)));
    CHECK_FALSE(Layer::is_perimeter_compatible(print, PrintRegion(config), PrintRegion(changed)));
}

// The area every layer of the object keeps clear of the walls for gap fill and concentric infill.
static double no_overlap_fill_area(const Print &print)
{
    double sum = 0.;
    for (const Layer *layer : print.objects().front()->layers())
        for (const LayerRegion *region : layer->regions())
            sum += area(region->fill_no_overlap_expolygons);
    return sum;
}

TEST_CASE("Generating the walls again leaves the no-overlap fill area of a fresh slice", "[Perimeters][Regression]")
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({ { "wall_loops", 2 }, { "gcode_comments", 1 } });
    Print print;
    Model model;
    init_print({ cube(20) }, print, model, config);
    print.process();

    // Only the walls are generated again.
    config.set_deserialize_strict({ { "wall_loops", 3 } });
    print.apply(model, config);
    print.process();

    Print fresh;
    Model fresh_model;
    init_print({ cube(20) }, fresh, fresh_model, config);
    fresh.process();
    REQUIRE(no_overlap_fill_area(fresh) > 0.);
    CHECK_THAT(no_overlap_fill_area(print), Catch::Matchers::WithinRel(no_overlap_fill_area(fresh), 1e-6));
}

// The expansion only retypes area as top solid infill, so it can do nothing where there is no top
// fill to begin with: zero top shell layers retypes the top surfaces as internal, and a top surface
// density of 0% leaves the top layer with walls only. The last section is the control - the same
// expansion on the same model does change the slice once a top fill exists - without which the two
// equality checks above it would hold for an unrelated reason.
TEST_CASE("Top surface expansion only acts where there is a top fill", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    auto lengths_for = [wall_generator](int top_shell_layers, const char *top_surface_density, double expansion) {
        DynamicPrintConfig config = base_config(wall_generator);
        config.set_deserialize_strict({
            { "top_shell_layers",      top_shell_layers },
            { "top_surface_density",   top_surface_density },
            { "top_surface_expansion", expansion },
        });
        Print print;
        init_and_process_print({ step_with_ledge() }, print, config);
        REQUIRE_FALSE(print.objects().empty());
        return slice_lengths(print);
    };

    SECTION("no top shell layers") {
        const SliceLengths off = lengths_for(0, "100%", 0.0);
        const SliceLengths on  = lengths_for(0, "100%", 2.0);
        REQUIRE(off.perimeters.size() == on.perimeters.size());
        CHECK_THAT(max_difference(off.perimeters, on.perimeters), Catch::Matchers::WithinAbs(0., 1.0));
        CHECK_THAT(max_difference(off.fills,      on.fills),      Catch::Matchers::WithinAbs(0., 1.0));
    }

    SECTION("zero top surface density") {
        const SliceLengths off = lengths_for(3, "0%", 0.0);
        const SliceLengths on  = lengths_for(3, "0%", 2.0);
        REQUIRE(off.perimeters.size() == on.perimeters.size());
        CHECK_THAT(max_difference(off.perimeters, on.perimeters), Catch::Matchers::WithinAbs(0., 1.0));
        CHECK_THAT(max_difference(off.fills,      on.fills),      Catch::Matchers::WithinAbs(0., 1.0));
    }

    SECTION("with a top fill the same expansion does change the slice") {
        const SliceLengths off = lengths_for(3, "100%", 0.0);
        const SliceLengths on  = lengths_for(3, "100%", 2.0);
        REQUIRE(off.fills.size() == on.fills.size());
        CHECK(max_difference(off.fills, on.fills) > scale_(0.5));
    }
}

// With no top shell the top surfaces are retyped as internal, so the top surface density has nothing
// left to control: there is no top fill, and only_one_wall_top - the one route from the density to the
// perimeters - is itself switched off for want of a top surface to act on.
TEST_CASE("Top surface density does not affect a slice without a top shell", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    auto lengths_for = [wall_generator](const char *top_surface_density) {
        DynamicPrintConfig config = base_config(wall_generator);
        config.set_deserialize_strict({
            { "top_shell_layers",    0 },
            { "only_one_wall_top",   true },
            { "top_surface_density", top_surface_density },
        });
        Print print;
        init_and_process_print({ step_with_ledge() }, print, config);
        REQUIRE_FALSE(print.objects().empty());
        return slice_lengths(print);
    };

    const SliceLengths solid = lengths_for("100%");
    const SliceLengths none  = lengths_for("0%");
    REQUIRE(solid.perimeters.size() == none.perimeters.size());
    CHECK_THAT(max_difference(solid.perimeters, none.perimeters), Catch::Matchers::WithinAbs(0., 1.0));
    CHECK_THAT(max_difference(solid.fills,      none.fills),      Catch::Matchers::WithinAbs(0., 1.0));
}

// On the ledge layer the inner walls are given up to the top fill, so that layer loses wall length.
// The handover needs a top fill that reaches the freed space: at a top surface density of 0% there is
// no top fill at all, and without top_surface_expansion the fill never grows over the walls. Either
// way the feature still runs, through the original generation, which keeps the inner walls up to the
// top boundary - putting that layer back between the plain and the one-wall slice.
TEST_CASE("Only one wall on top surfaces drops inner walls only where a top fill replaces them", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    auto ledge_perimeters_for = [wall_generator](bool only_one_wall_top, const char *top_surface_density, double expansion) {
        DynamicPrintConfig config = base_config(wall_generator);
        config.set_deserialize_strict({
            { "only_one_wall_top",     only_one_wall_top },
            { "top_surface_density",   top_surface_density },
            { "top_surface_expansion", expansion },
        });
        Print print;
        init_and_process_print({ step_with_ledge() }, print, config);
        REQUIRE_FALSE(print.objects().empty());
        return perimeter_length_at(print, ledge_z);
    };

    const double plain              = ledge_perimeters_for(false, "100%", 2.0);
    const double one_wall           = ledge_perimeters_for(true,  "100%", 2.0);
    const double one_wall_no_fill   = ledge_perimeters_for(true,  "0%",   2.0);
    const double one_wall_no_expand = ledge_perimeters_for(true,  "100%", 0.0);

    REQUIRE(plain > 0.);
    CHECK(one_wall < plain);
    // Both fall back to the original generation, which cuts the walls back to the top boundary but not past it.
    CHECK(one_wall_no_fill > one_wall);
    CHECK(one_wall_no_fill < plain);
    CHECK(one_wall_no_expand > one_wall);
    CHECK(one_wall_no_expand < plain);
}

// The bottom counterpart: the first layer is thinned to a single wall only where a bottom shell fills the
// space behind it. With no bottom shell layers the bottom surfaces are retyped as internal, so that wall
// would ring sparse infill on the bed - the option is switched off instead, and the GUI hides it in that
// state so a profile that left it enabled cannot act behind a hidden checkbox.
TEST_CASE("Only one wall on the first layer needs a bottom shell", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    auto first_layer_perimeters_for = [wall_generator](bool only_one_wall_first_layer, int bottom_shell_layers) {
        DynamicPrintConfig config = base_config(wall_generator);
        config.set_deserialize_strict({
            { "only_one_wall_first_layer", only_one_wall_first_layer },
            { "bottom_shell_layers",       bottom_shell_layers },
        });
        Print print;
        init_and_process_print({ step_with_ledge() }, print, config);
        REQUIRE_FALSE(print.objects().empty());
        return perimeter_length_at(print, first_layer_z);
    };

    const double plain             = first_layer_perimeters_for(false, 3);
    const double one_wall          = first_layer_perimeters_for(true,  3);
    // Both at zero bottom shell layers, so everything else that setting changes cancels out between them.
    const double plain_no_shell    = first_layer_perimeters_for(false, 0);
    const double one_wall_no_shell = first_layer_perimeters_for(true,  0);

    REQUIRE(plain > 0.);
    CHECK(one_wall < plain);
    // No bottom shell: the option is inert, down to the same walls an unchecked box gives.
    CHECK_THAT(one_wall_no_shell, Catch::Matchers::WithinAbs(plain_no_shell, 1.0));
}

namespace {

// A 40x40x5 base with a 10x10x10 post in each corner. The inner walls of the base's top layer run along the
// ledge between two posts, so every vertex of a loop sits inside the posts, which keep rising, while the side
// between two posts runs over the top surface.
Print &base_with_corner_posts(Print &print, Model &model, const DynamicPrintConfig &config)
{
    ModelObject *object = model.add_object();
    object->name = "base_with_corner_posts.stl";
    object->add_volume(make_cube(40., 40., 5.), ModelVolumeType::MODEL_PART, false);
    for (const double x : { 0., 30. })
        for (const double y : { 0., 30. }) {
            TriangleMesh post = make_cube(10., 10., 10.);
            post.translate(float(x), float(y), 0.f);
            object->add_volume(std::move(post), ModelVolumeType::MODEL_PART, false);
        }
    object->add_instance();
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    print.process();
    return print;
}

const Layer *layer_at(const Print &print, double print_z)
{
    for (const Layer *layer : print.objects().front()->layers())
        if (std::abs(layer->print_z - print_z) < 1e-4)
            return layer;
    return nullptr;
}

// Length of the top surface fill on a layer.
double top_fill_length(const Layer &layer)
{
    double len = 0.;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->fills.flatten().entities)
            if (is_top_surface(entity->role()))
                len += entity->length();
    return unscale<double>(len);
}

// Length of the inner-wall centerline lying inside the top surface fill on a layer.
double inner_wall_over_top_fill(const Layer &layer)
{
    double over = 0.;
    for (const LayerRegion *region : layer.regions()) {
        Polygons top_fill;
        for (const ExtrusionEntity *entity : region->fills.flatten().entities)
            if (is_top_surface(entity->role()))
                append(top_fill, entity->polygons_covered_by_width());
        if (top_fill.empty())
            continue;
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (is_internal_perimeter(entity->role()))
                over += total_length(intersection_pl(entity->as_polylines(), top_fill));
    }
    return unscale<double>(over);
}

// Length of the inner walls on a layer.
double inner_wall_length(const Layer &layer)
{
    double len = 0.;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (is_internal_perimeter(entity->role()))
                len += entity->length();
    return unscale<double>(len);
}

// Length of the inner-wall centerline inside the given area on a layer.
double inner_wall_length_inside(const Layer &layer, const ExPolygons &area)
{
    double len = 0.;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (is_internal_perimeter(entity->role()))
                len += total_length(intersection_pl(entity->as_polylines(), area));
    return unscale<double>(len);
}

// One object made of the given parts, sliced.
Print &object_of_parts(Print &print, Model &model, const DynamicPrintConfig &config, std::vector<TriangleMesh> parts)
{
    ModelObject *object = model.add_object();
    object->name = "parts.stl";
    for (TriangleMesh &part : parts)
        object->add_volume(std::move(part), ModelVolumeType::MODEL_PART, false);
    object->add_instance();
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    print.process();
    return print;
}

// A 40x20x5 block carrying a 40x40 plate, which overhangs the block by a 20mm shelf on one side. The first
// layer of the plate has a bottom surface over the shelf and none over the block.
Print &block_with_shelf(Print &print, Model &model, const DynamicPrintConfig &config, double plate_height = 3.)
{
    TriangleMesh plate = make_cube(40., 40., plate_height);
    plate.translate(0.f, 0.f, 5.f);
    return object_of_parts(print, model, config, { make_cube(40., 20., 5.), std::move(plate) });
}

// A 40x40x3 plate on a 10x10x5 post under its middle. The first layer of the plate is a bridge around the post.
Print &plate_on_post(Print &print, Model &model, const DynamicPrintConfig &config)
{
    TriangleMesh post = make_cube(10., 10., 5.);
    post.translate(15.f, 15.f, 0.f);
    TriangleMesh plate = make_cube(40., 40., 3.);
    plate.translate(0.f, 0.f, 5.f);
    return object_of_parts(print, model, config, { std::move(post), std::move(plate) });
}

// The first layer of the plate.
const double shelf_z = 5.2;

// A frustum from radius 20 down to 10 over a height of 10, upside down: it widens at 45 degrees.
TriangleMesh widening_frustum()
{
    TriangleMesh mesh(its_make_frustum(20., 10.));
    mesh.mirror_z();
    return mesh;
}

// Length of the bridge infill inside the given area on a layer.
double bridge_fill_inside(const Layer &layer, const ExPolygons &area)
{
    double len = 0.;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->fills.flatten().entities)
            if (is_bridge(entity->role()))
                len += total_length(intersection_pl(entity->as_polylines(), area));
    return unscale<double>(len);
}

// The bottom surface of a layer, less 1mm along the layer below, where the walls running on over it may reach.
ExPolygons bottom_surface_core(const Layer &layer)
{
    return diff_ex(layer.lslices, offset(layer.lower_layer->lslices, scaled<float>(1.)));
}

// Length of the inner walls, overhanging ones included, inside the given area on a layer.
double inner_walls_inside(const Layer &layer, const ExPolygons &area)
{
    double len = 0.;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities)
            if (is_inner_wall(*entity))
                len += total_length(intersection_pl(entity->as_polylines(), area));
    return unscale<double>(len);
}

} // namespace

// The plate's inner walls over the shelf go, cut there by Arachne and dropped whole by classic, and the bottom
// fill takes their place. The block below and the plate's layers above have no bottom surface, so they keep their
// walls, and the first layer is left to only_one_wall_first_layer.
TEST_CASE("Only one wall on bottom surfaces drops the inner walls over a bottom surface", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    struct Result {
        double       inner_walls_over_shelf;
        SliceLengths lengths;
    };
    auto slice = [wall_generator](bool only_one_wall_bottom) {
        DynamicPrintConfig config = base_config(wall_generator);
        config.set_deserialize_strict({ { "only_one_wall_bottom", only_one_wall_bottom } });
        Print print;
        Model model;
        block_with_shelf(print, model, config);
        const Layer *shelf = layer_at(print, shelf_z);
        REQUIRE(shelf != nullptr);
        REQUIRE(shelf->lower_layer != nullptr);
        return Result{ inner_walls_inside(*shelf, bottom_surface_core(*shelf)), slice_lengths(print) };
    };
    const Result plain    = slice(false);
    const Result one_wall = slice(true);

    // 3 walls: the 2 inner ones run along 3 sides of the shelf.
    REQUIRE(plain.inner_walls_over_shelf > 100.);
    CHECK_THAT(one_wall.inner_walls_over_shelf, Catch::Matchers::WithinAbs(0., 0.1));

    // Layers at initial_layer_print_height + k * layer_height.
    const size_t shelf_layer = size_t(std::lround((shelf_z - first_layer_z) / 0.2));
    REQUIRE(plain.lengths.fills.size() == one_wall.lengths.fills.size());
    REQUIRE(shelf_layer + 1 < plain.lengths.fills.size());
    CHECK(one_wall.lengths.fills[shelf_layer] > plain.lengths.fills[shelf_layer]);
    for (size_t i = 0; i < plain.lengths.perimeters.size(); ++ i)
        if (i != shelf_layer) {
            CAPTURE(i);
            CHECK_THAT(one_wall.lengths.perimeters[i], Catch::Matchers::WithinAbs(plain.lengths.perimeters[i], 1.0));
        }
}

// Zero bottom shell layers retype the bottom surfaces as internal, so the option has nothing to act on.
TEST_CASE("Only one wall on bottom surfaces needs a bottom shell", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    auto shelf_perimeters_for = [wall_generator](bool only_one_wall_bottom) {
        DynamicPrintConfig config = base_config(wall_generator);
        config.set_deserialize_strict({
            { "only_one_wall_bottom", only_one_wall_bottom },
            { "bottom_shell_layers",  0 },
        });
        Print print;
        Model model;
        block_with_shelf(print, model, config);
        return perimeter_length_at(print, shelf_z);
    };

    const double plain = shelf_perimeters_for(false);
    REQUIRE(plain > 0.);
    CHECK_THAT(shelf_perimeters_for(true), Catch::Matchers::WithinAbs(plain, 1.0));
}

// Each layer of an overhanging slope has a bottom surface, a strip as wide as the slope steps out per layer: 0.2mm
// for a 45 degree slope at 0.2mm layers, narrower than the one wall threshold, so the slope keeps its walls.
TEST_CASE("Only one wall on bottom surfaces leaves the walls of an overhanging slope", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    auto lengths_for = [wall_generator](bool only_one_wall_bottom) {
        DynamicPrintConfig config = base_config(wall_generator);
        config.set_deserialize_strict({
            { "only_one_wall_bottom",  only_one_wall_bottom },
            { "min_width_top_surface", "300%" },
        });
        Print print;
        init_and_process_print({ widening_frustum() }, print, config);
        REQUIRE_FALSE(print.objects().empty());
        return slice_lengths(print);
    };

    const SliceLengths plain    = lengths_for(false);
    const SliceLengths one_wall = lengths_for(true);
    REQUIRE(plain.perimeters.size() == one_wall.perimeters.size());
    CHECK_THAT(max_difference(plain.perimeters, one_wall.perimeters), Catch::Matchers::WithinAbs(0., 1.0));
}

namespace {

// A 30x20x2 roof bridging from a 10x20x5 block to a wall `wall` wide at the other end.
Print &roof_on_block_and_wall(Print &print, Model &model, const DynamicPrintConfig &config, double wall)
{
    TriangleMesh support = make_cube(wall, 20., 5.);
    support.translate(float(30. - wall), 0.f, 0.f);
    TriangleMesh roof = make_cube(30., 20., 2.);
    roof.translate(0.f, 0.f, 5.f);
    return object_of_parts(print, model, config, { make_cube(10., 20., 5.), std::move(support), std::move(roof) });
}

// Area of `area` on a layer, less a hairline along its edge, that no extrusion covers, in mm^2.
double uncovered_area(const Layer &layer, const ExPolygons &area)
{
    Polygons covered;
    for (const LayerRegion *region : layer.regions())
        for (const ExtrusionEntityCollection *coll : { &region->perimeters, &region->fills, &region->thin_fills })
            for (const ExtrusionEntity *entity : coll->flatten().entities)
                append(covered, entity->polygons_covered_by_width());
    double uncovered = 0.;
    for (const ExPolygon &gap : opening_ex(diff_ex(offset_ex(area, -scaled<float>(0.05)), union_(covered)), scaled<float>(0.05)))
        uncovered += gap.area();
    return uncovered * SCALING_FACTOR * SCALING_FACTOR;
}

} // namespace

// The walls cut over the roof's bridge can reach past it onto the 1.5mm wall carrying it, and the fill has to take all
// they leave: no part of the wall's top is left without an extrusion.
TEST_CASE("Only one wall on bottom surfaces leaves no gap where it cuts the walls", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    DynamicPrintConfig config = base_config(wall_generator);
    config.set_deserialize_strict({ { "only_one_wall_bottom", true } });
    Print print;
    Model model;
    roof_on_block_and_wall(print, model, config, 1.5);
    const Layer *roof = layer_at(print, shelf_z);
    REQUIRE(roof != nullptr);
    REQUIRE(roof->lower_layer != nullptr);
    ExPolygons thin_wall;
    for (const ExPolygon &support : roof->lower_layer->lslices)
        if (support.area() < scaled<double>(2.) * scaled<double>(30.))
            thin_wall.emplace_back(support);
    REQUIRE(thin_wall.size() == 1);
    CHECK_THAT(uncovered_area(*roof, thin_wall), Catch::Matchers::WithinAbs(0., 0.5));
}

// The bridge around the post has a hole over it, which only an inward expansion fills; the edge of the shelf's bridge
// runs along the block, and only an outward expansion pushes it over the block. Without the expansion neither bridge
// reaches more than its anchor into the part below.
TEST_CASE("Bottom surface expansion grows a bridge over the part below it in the chosen direction", "[Perimeters]")
{
    const std::string direction = GENERATE(as<std::string>{}, "inward_and_outward", "inward", "outward");
    CAPTURE(direction);

    // Bridge infill on the first layer of the plate, more than 3mm inside the part below it.
    auto bridge_over_part_below = [](const Print &print) {
        const Layer *layer = layer_at(print, shelf_z);
        REQUIRE(layer != nullptr);
        REQUIRE(layer->lower_layer != nullptr);
        return bridge_fill_inside(*layer, offset_ex(layer->lower_layer->lslices, -scaled<float>(3.)));
    };
    auto config_for = [&direction](double expansion) {
        DynamicPrintConfig config = base_config("arachne");
        config.set_deserialize_strict({
            { "bottom_surface_expansion",           expansion },
            { "bottom_surface_expansion_direction", direction },
        });
        return config;
    };
    auto over_post = [&](double expansion) {
        Print print;
        Model model;
        plate_on_post(print, model, config_for(expansion));
        return bridge_over_part_below(print);
    };
    auto over_block = [&](double expansion) {
        Print print;
        Model model;
        block_with_shelf(print, model, config_for(expansion));
        return bridge_over_part_below(print);
    };

    CHECK_THAT(over_post(0.), Catch::Matchers::WithinAbs(0., 0.5));
    CHECK_THAT(over_block(0.), Catch::Matchers::WithinAbs(0., 0.5));
    if (direction == "outward")
        CHECK_THAT(over_post(6.), Catch::Matchers::WithinAbs(0., 0.5));
    else
        CHECK(over_post(6.) > 10.);
    if (direction == "inward")
        CHECK_THAT(over_block(6.), Catch::Matchers::WithinAbs(0., 0.5));
    else
        CHECK(over_block(6.) > 10.);
}

// A one-layer plate on a block is a bridge over the shelf and a top surface over the block, with nothing else on that
// layer for the bridge to grow into: the top surface is never claimed.
TEST_CASE("Bottom surface expansion never claims a top surface", "[Perimeters]")
{
    auto fills_for = [](double expansion) {
        DynamicPrintConfig config = base_config("arachne");
        config.set_deserialize_strict({ { "bottom_surface_expansion", expansion } });
        Print print;
        Model model;
        block_with_shelf(print, model, config, 0.2);
        return slice_lengths(print).fills;
    };

    const std::vector<double> plain    = fills_for(0.);
    const std::vector<double> expanded = fills_for(6.);
    REQUIRE_FALSE(plain.empty());
    CHECK_THAT(max_difference(plain, expanded), Catch::Matchers::WithinAbs(0., 1.0));
}

// The bottom surface each layer of a 45 degree slope steps out by is a 0.2mm strip, narrower than two infill lines,
// so the expansion leaves it alone.
TEST_CASE("Bottom surface expansion leaves the steps of an overhanging slope alone", "[Perimeters]")
{
    auto lengths_for = [](double expansion) {
        DynamicPrintConfig config = base_config("arachne");
        config.set_deserialize_strict({ { "bottom_surface_expansion", expansion } });
        Print print;
        init_and_process_print({ widening_frustum() }, print, config);
        REQUIRE_FALSE(print.objects().empty());
        return slice_lengths(print);
    };

    const SliceLengths plain    = lengths_for(0.);
    const SliceLengths expanded = lengths_for(6.);
    REQUIRE(plain.fills.size() == expanded.fills.size());
    CHECK_THAT(max_difference(plain.fills, expanded.fills), Catch::Matchers::WithinAbs(0., 1.0));
    CHECK_THAT(max_difference(plain.perimeters, expanded.perimeters), Catch::Matchers::WithinAbs(0., 1.0));
}

// A wall runs over the top surface wherever any part of it is over that surface, which a per-vertex test does
// not see when the wall crosses the top between two vertices that both sit over the geometry that keeps
// rising. The inner walls of a base between its corner posts are exactly that: the top fill covers them, so
// the perimeter generator has to give them up rather than print the fill over them.
TEST_CASE("Only one wall on top surfaces keeps the top fill off inner walls that cross it between their vertices", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    DynamicPrintConfig config = base_config(wall_generator);
    config.set_deserialize_strict({
        { "only_one_wall_top",     true },
        { "top_surface_expansion", 2.0 },
    });
    Print print;
    Model model;
    base_with_corner_posts(print, model, config);

    const Layer *ledge = layer_at(print, ledge_z);
    REQUIRE(ledge != nullptr);
    // The ledge layer has a top fill to keep clear, and the layer below still has the inner walls, so the
    // check below is about which walls survive the ledge and not about the shape lacking either.
    REQUIRE(top_fill_length(*ledge) > 0.);
    const Layer *below = layer_at(print, ledge_z - 0.2);
    REQUIRE(below != nullptr);
    REQUIRE(inner_wall_length(*below) > 0.);

    CHECK(inner_wall_over_top_fill(*ledge) < 1.0);
}

// Arachne cuts its inner walls at the top surface instead of dropping them, so the walls under the posts stay. Each
// post sits on two outer sides of the base, each carrying both inner walls of wall_loops 3: 4 x 2 x 2 x 10mm, of
// which the cut at the inner sides of the posts may take some, but not half.
TEST_CASE("Only one wall on top surfaces keeps the Arachne inner walls under the geometry that keeps rising", "[Perimeters]")
{
    DynamicPrintConfig config = base_config("arachne");
    config.set_deserialize_strict({
        { "only_one_wall_top",     true },
        { "top_surface_expansion", 2.0 },
    });
    Print print;
    Model model;
    base_with_corner_posts(print, model, config);

    const Layer *ledge = layer_at(print, ledge_z);
    REQUIRE(ledge != nullptr);
    REQUIRE(ledge->upper_layer != nullptr);
    CHECK(inner_wall_length_inside(*ledge, ledge->upper_layer->lslices) > 0.5 * 4 * 2 * 2 * 10.);
}

// With the precise outer wall off and equal wall spacings, the first inner wall lies exactly on the edge of the band
// next to the outer wall that split_top_surfaces() counts as not top, while the top fill covers it. A ledge along the
// whole outer wall gives that wall no other crossing to be caught by.
TEST_CASE("Only one wall on top surfaces keeps the top fill off the inner wall beside the outer wall", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    DynamicPrintConfig config = base_config(wall_generator);
    config.set_deserialize_strict({
        { "only_one_wall_top",     true },
        { "top_surface_expansion", 2.0 },
        { "precise_outer_wall",    false },
    });
    Print print;
    init_and_process_print({ step_with_ledge() }, print, config);

    const Layer *ledge = layer_at(print, ledge_z);
    REQUIRE(ledge != nullptr);
    REQUIRE(top_fill_length(*ledge) > 0.);
    CHECK(inner_wall_over_top_fill(*ledge) < 1.0);
}

namespace {

// The last layer of the tab, whose top surface shares an island with the tube walls rising past it.
const double tab_top_z = 5.0;

// With the widths below the tube walls are 1.10mm wide once the precise outer wall offset (0.043mm a side) is
// taken off. That is narrower than 3 outer wall spacings (3 x 0.377 = 1.131mm), so an Arachne pass limited to a
// single wall fills it by widening its 2 beads, yet wide enough for the full 2 wall pass to add a middle wall
// (from 1.062mm).
const double narrow_wall = 1.186;

// A 20x30x10 tube with narrow_wall thick walls, and a 20x8x5 tab against its -Y side.
Print &tube_with_tab(Print &print, Model &model, const DynamicPrintConfig &config)
{
    ModelObject *object = model.add_object();
    object->name = "tube_with_tab.stl";
    object->add_volume(make_cube(20., 30., 10.), ModelVolumeType::MODEL_PART, false);
    // Overlaps the tube wall by 0.5mm so the two parts slice as one island.
    TriangleMesh tab = make_cube(20., 8.5, 5.);
    tab.translate(0.f, -8.f, 0.f);
    object->add_volume(std::move(tab), ModelVolumeType::MODEL_PART, false);
    TriangleMesh bore = make_cube(20. - 2. * narrow_wall, 30. - 2. * narrow_wall, 12.);
    bore.translate(float(narrow_wall), float(narrow_wall), -1.f);
    object->add_volume(std::move(bore), ModelVolumeType::NEGATIVE_VOLUME, false);
    object->add_instance();
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    return print;
}

// Every width the narrow_wall arithmetic depends on, so none of them rests on a default.
DynamicPrintConfig narrow_wall_config(bool only_one_wall_top, double top_surface_expansion)
{
    DynamicPrintConfig config = base_config("arachne");
    config.set_deserialize_strict({
        { "wall_loops",            2 },
        { "nozzle_diameter",       "0.4" },
        { "line_width",            0.42 },
        { "outer_wall_line_width", 0.42 },
        { "inner_wall_line_width", 0.45 },
        { "min_bead_width",        "85%" },
        { "precise_outer_wall",    true },
        { "wall_sequence",         "inner wall/outer wall" },
        { "only_one_wall_top",     only_one_wall_top },
        { "top_surface_expansion", top_surface_expansion },
    });
    return config;
}

// Inner wall length the layer at print_z extrudes within 3mm of its +Y edge: the tube wall facing away from the tab.
double far_wall_inner_wall_length(const Print &print, double print_z)
{
    for (const Layer *layer : print.objects().front()->layers()) {
        if (std::abs(layer->print_z - print_z) > EPSILON)
            continue;
        BoundingBox band = get_extents(layer->lslices);
        band.min.y()     = band.max.y() - scaled<coord_t>(3.);

        Polylines inner_walls;
        auto      collect = [&inner_walls](const ExtrusionPaths &paths) {
            for (const ExtrusionPath &path : paths)
                if (path.role() == erPerimeter)
                    inner_walls.emplace_back(path.as_polyline());
        };
        for (const LayerRegion *region : layer->regions()) {
            const ExtrusionEntityCollection walls = region->perimeters.flatten();
            for (const ExtrusionEntity *entity : walls.entities) {
                if (const auto *loop = dynamic_cast<const ExtrusionLoop*>(entity))
                    collect(loop->paths);
                else if (const auto *multi_path = dynamic_cast<const ExtrusionMultiPath*>(entity))
                    collect(multi_path->paths);
                else if (const auto *path = dynamic_cast<const ExtrusionPath*>(entity))
                    collect({ *path });
            }
        }
        return unscaled<double>(total_length(intersection_pl(inner_walls, band.polygon())));
    }
    return 0.;
}

} // namespace

// only_one_wall_top first lays out an island with a single Arachne wall and generates the inner walls inside it.
// On a wall narrower than 3 outer wall spacings that single wall pass widens its 2 beads to fill the wall and leaves
// no room for the middle wall, which is only intended over the top surface. The tube walls away from the tab are not
// under the tab's top surface, so on the tab's last layer they keep the inner wall they get with the option off.
TEST_CASE("Only one wall on top surfaces keeps the inner walls of narrow walls away from the top surface", "[Perimeters]")
{
    // 0 re-onions the region beside the top surface, 2 clips the inner walls over it.
    const double top_surface_expansion = GENERATE(0.0, 2.0);
    CAPTURE(top_surface_expansion);

    struct TabTopLayer {
        double perimeters;
        double far_wall_inner_walls;
    };
    auto tab_top_layer_for = [top_surface_expansion](bool only_one_wall_top) {
        Print print;
        Model model;
        tube_with_tab(print, model, narrow_wall_config(only_one_wall_top, top_surface_expansion));
        print.process();
        REQUIRE_FALSE(print.objects().empty());
        return TabTopLayer{ perimeter_length_at(print, tab_top_z), far_wall_inner_wall_length(print, tab_top_z) };
    };

    const TabTopLayer plain    = tab_top_layer_for(false);
    const TabTopLayer one_wall = tab_top_layer_for(true);

    // The option acts on this layer: the inner walls under the tab's top surface are gone.
    REQUIRE(plain.far_wall_inner_walls > 10.);
    CHECK(one_wall.perimeters < plain.perimeters);
    CHECK_THAT(one_wall.far_wall_inner_walls, Catch::Matchers::WithinAbs(plain.far_wall_inner_walls, 1.0));
}

namespace {

// The layer that closes the cavity of box_over_cavity(), the first one printed over air.
const double cavity_ceiling_z = 6.2;

// A cone standing on its tip, flaring by 5mm of radius per mm of height: at a layer height of 0.2 every
// wall of a layer lands a full millimetre outside the one below, entirely off the layer below but right
// alongside the walls printed with it.
TriangleMesh flared_cone()
{
    TriangleMesh cone = make_cone(20., 4.);
    cone.mirror(Z);
    cone.translate(0., 0., 4.);
    return cone;
}

// A 30mm box holding a 20mm cavity from z=2 to z=6, with a 4mm hole punched down through the ceiling
// of that cavity. The layer at cavity_ceiling_z bridges the cavity, and the walls of the hole sit in
// the middle of that bridge, 15mm clear of anything the layer below supports.
Print &box_over_cavity(Print &print, Model &model, const DynamicPrintConfig &config)
{
    ModelObject *object = model.add_object();
    object->name = "box_over_cavity.stl";
    object->add_volume(make_cube(30., 30., 8.), ModelVolumeType::MODEL_PART, false);
    TriangleMesh cavity = make_cube(20., 20., 4.);
    cavity.translate(5.f, 5.f, 2.f);
    object->add_volume(std::move(cavity), ModelVolumeType::NEGATIVE_VOLUME, false);
    TriangleMesh hole = make_cube(4., 4., 6.);
    hole.translate(13.f, 13.f, 5.f);
    object->add_volume(std::move(hole), ModelVolumeType::NEGATIVE_VOLUME, false);
    object->add_instance();
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    return print;
}

// Every setting the assertions below depend on, so none of them rests on a default.
DynamicPrintConfig unsupported_walls_config(const char *wall_generator, bool unsupported_wall_last)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "wall_generator",             wall_generator },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "wall_loops",                 3 },
        { "detect_overhang_wall",       true },
        // Outer wall first, so an unsupported loop only ends up last if the feature puts it there.
        { "wall_sequence",              "outer wall/inner wall" },
        { "is_infill_first",            false },
        { "sparse_infill_density",      "15%" },
        { "unsupported_wall_last",      unsupported_wall_last },
        { "gcode_comments",             true },
    });
    return config;
}

// A loop extruded entirely in mid air: every one of its paths is an overhang.
bool unsupported_loop(const ExtrusionEntity *entity)
{
    if (! entity->is_loop())
        return false;
    const ExtrusionPaths &paths = static_cast<const ExtrusionLoop *>(entity)->paths;
    return ! paths.empty() && std::all_of(paths.begin(), paths.end(),
                                          [](const ExtrusionPath &path) { return path.role() == erOverhangPerimeter; });
}

// The loops of every wall island of the print, island by island, in extrusion order.
std::vector<std::vector<const ExtrusionLoop*>> wall_islands(const Print &print)
{
    std::vector<std::vector<const ExtrusionLoop*>> islands;
    for (const Layer *layer : print.objects().front()->layers())
        for (const LayerRegion *region : layer->regions())
            for (const ExtrusionEntity *island : region->perimeters.entities) {
                std::vector<const ExtrusionLoop*> loops;
                for (const ExtrusionEntity *entity : static_cast<const ExtrusionEntityCollection*>(island)->entities)
                    if (entity->is_loop())
                        loops.push_back(static_cast<const ExtrusionLoop*>(entity));
                islands.push_back(std::move(loops));
            }
    return islands;
}

// Islands where a loop that is anchored is extruded after one that is not.
int islands_with_a_supported_loop_last(const Print &print)
{
    int count = 0;
    for (const std::vector<const ExtrusionLoop*> &loops : wall_islands(print)) {
        bool seen_unsupported = false;
        for (const ExtrusionLoop *loop : loops) {
            if (unsupported_loop(loop))
                seen_unsupported = true;
            else if (seen_unsupported) {
                ++ count;
                break;
            }
        }
    }
    return count;
}

// The unsupported loops of the print, and those of them held back for the infill.
std::vector<const ExtrusionLoop*> unsupported_loops(const Print &print, double print_z = -1.)
{
    std::vector<const ExtrusionLoop*> loops;
    for (const Layer *layer : print.objects().front()->layers()) {
        if (print_z >= 0. && std::abs(layer->print_z - print_z) > EPSILON)
            continue;
        for (const LayerRegion *region : layer->regions())
            for (const ExtrusionEntity *island : region->perimeters.entities)
                for (const ExtrusionEntity *entity : static_cast<const ExtrusionEntityCollection*>(island)->entities)
                    if (unsupported_loop(entity))
                        loops.push_back(static_cast<const ExtrusionLoop*>(entity));
    }
    return loops;
}

int loops_held_back_for_infill(const std::vector<const ExtrusionLoop*> &loops)
{
    return int(std::count_if(loops.begin(), loops.end(), [](const ExtrusionLoop *loop) { return loop->print_after_infill; }));
}

// The G-code emitted at `print_z`, so the order of one layer can be read on its own.
std::string layer_gcode(const std::string &gcode, double print_z)
{
    std::string out;
    GCodeReader reader;
    reader.parse_buffer(gcode, [&out, print_z](GCodeReader &self, const GCodeReader::GCodeLine &line) {
        if (std::abs(self.z() - print_z) < EPSILON)
            out += line.raw() + "\n";
    });
    return out;
}

} // namespace

// Whatever the wall order asks for, a loop with nothing under it cannot be extruded before the loops it
// leans on. The flared cone gives every layer an outer wall that lands completely off the one below, and
// the outer wall first sequence would otherwise put it down before any of them.
TEST_CASE("Unsupported wall loops are extruded after the walls that anchor them", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    auto slice_cone = [wall_generator](bool unsupported_wall_last, Print &print) {
        init_and_process_print({ flared_cone() }, print, unsupported_walls_config(wall_generator, unsupported_wall_last));
        REQUIRE_FALSE(print.objects().empty());
    };

    Print on;
    slice_cone(true, on);
    // Without unsupported loops to reorder the rest of the test would pass on an empty print.
    REQUIRE(unsupported_loops(on).size() > 0);
    CHECK(islands_with_a_supported_loop_last(on) == 0);

    SECTION("the held back loops run innermost first") {
        for (const std::vector<const ExtrusionLoop*> &loops : wall_islands(on)) {
            int previous_inset = std::numeric_limits<int>::max();
            for (const ExtrusionLoop *loop : loops)
                if (unsupported_loop(loop)) {
                    CHECK(loop->inset_idx <= previous_inset);
                    previous_inset = loop->inset_idx;
                }
        }
    }

    SECTION("switched off, the configured wall order is left alone") {
        Print off;
        slice_cone(false, off);
        REQUIRE(unsupported_loops(off).size() == unsupported_loops(on).size());
        // Outer wall first puts the unsupported outer wall ahead of the walls behind it.
        CHECK(islands_with_a_supported_loop_last(off) > 0);
    }
}

// A loop the walls cannot reach is a different case: only the bridges of its own layer will ever hold it,
// so it has to wait for them - while a loop that runs alongside a wall keeps its place, because the
// bridges anchor on it instead.
TEST_CASE("A wall loop out of reach of the layer below waits for the infill", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    Print print;
    Model model;
    box_over_cavity(print, model, unsupported_walls_config(wall_generator, true));
    print.process();

    const std::vector<const ExtrusionLoop*> hole_loops = unsupported_loops(print, cavity_ceiling_z);
    REQUIRE(hole_loops.size() > 0);
    CHECK(loops_held_back_for_infill(hole_loops) == int(hole_loops.size()));

    SECTION("a loop alongside a supported wall is not held back") {
        Print cone;
        init_and_process_print({ flared_cone() }, cone, unsupported_walls_config(wall_generator, true));
        const std::vector<const ExtrusionLoop*> loops = unsupported_loops(cone);
        REQUIRE(loops.size() > 0);
        CHECK(loops_held_back_for_infill(loops) == 0);
    }

    SECTION("switched off, no loop is held back") {
        Print off;
        Model off_model;
        box_over_cavity(off, off_model, unsupported_walls_config(wall_generator, false));
        off.process();
        const std::vector<const ExtrusionLoop*> loops = unsupported_loops(off, cavity_ceiling_z);
        REQUIRE(loops.size() == hole_loops.size());
        CHECK(loops_held_back_for_infill(loops) == 0);
    }
}

// The held back loops reach the G-code in a second pass, after the infill of their layer: on the layer
// that closes the cavity the walls of the hole are extruded once the bridge is down, so the layer emits
// perimeters, then infill, then the perimeters that were waiting for it.
TEST_CASE("Loops waiting for the infill are extruded after it", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    auto ceiling_roles = [wall_generator](bool unsupported_wall_last) {
        Print print;
        Model model;
        box_over_cavity(print, model, unsupported_walls_config(wall_generator, unsupported_wall_last));
        const std::string layer = layer_gcode(gcode(print), cavity_ceiling_z);
        REQUIRE_FALSE(layer.empty());
        return role_sequence(layer, { "perimeter", "infill" });
    };

    CHECK(ceiling_roles(true)  == std::vector<std::string>{ "perimeter", "infill", "perimeter" });
    CHECK(ceiling_roles(false) == std::vector<std::string>{ "perimeter", "infill" });
}

namespace {

// The rib spans z=[0,5] and the slab z=[5,6], so this is the slab's first layer - the only one whose
// support comes from the rib rather than from the slab below it.
const double slab_first_layer_z = 5.2;

// Rib widths either side of what the wall generators can print. At a 0.4mm nozzle the classic generator
// builds nothing thinner than nozzle/3 = 0.133mm and Arachne drops anything below min_feature_size, 25%
// of the nozzle = 0.1mm. 0.08mm is under both thresholds, 0.3mm over both.
const double unprintable_rib = 0.08;
const double printable_rib   = 0.3;

// A 4x5mm anchor tower carrying a 20x5mm slab at z=[5,6], with a rib `rib_width` wide running the whole
// length of the slab beneath its y=0 edge; a `rib_width` of 0 leaves the rib out. Nothing else is under
// that edge, so whether the wall along it is an overhang rests entirely on the rib. Overhang detection
// grows the lower slices by half the nozzle diameter before it asks, which carries either rib past the
// 0.21mm from the slab edge to that wall - the unprintable one only fails to reach it once it is filtered
// out for being unprintable.
Print &slab_over_rib(Print &print, Model &model, double rib_width, const DynamicPrintConfig &config)
{
    ModelObject *object = model.add_object();
    object->name = "slab_over_rib.stl";
    object->add_volume(make_cube(4., 5., 6.), ModelVolumeType::MODEL_PART, false);
    if (rib_width > 0.) {
        TriangleMesh rib = make_cube(20., rib_width, 5.);
        rib.translate(4.f, 0.f, 0.f);
        object->add_volume(std::move(rib), ModelVolumeType::MODEL_PART, false);
    }
    TriangleMesh slab = make_cube(20., 5., 1.);
    slab.translate(4.f, 0.f, 5.f);
    object->add_volume(std::move(slab), ModelVolumeType::MODEL_PART, false);
    object->add_instance();
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    return print;
}

// Every setting the assertions below depend on, so none of them rests on a default. The wall line widths
// are pinned because the rib widths above are chosen against the distance from the slab edge to its outer
// wall, and min_feature_size because it is one of the two thresholds under test.
DynamicPrintConfig printable_rib_config(const char *wall_generator, bool detect_thin_wall)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "wall_generator",                wall_generator },
        { "layer_height",                  0.2 },  // puts a layer boundary exactly on the top of the rib
        { "initial_layer_print_height",    0.2 },
        { "nozzle_diameter",               "0.4" },
        { "outer_wall_line_width",         0.42 },
        { "inner_wall_line_width",         0.45 },
        { "wall_loops",                    2 },
        { "detect_overhang_wall",          true },
        { "detect_thin_wall",              detect_thin_wall },
        { "min_feature_size",              "25%" },
        { "raft_layers",                   0 },
        // Anything that adds, drops or reorders walls would move length between the roles being counted.
        { "extra_perimeters_on_overhangs", false },
        { "overhang_reverse",              false },
        { "only_one_wall_top",             false },
        { "only_one_wall_first_layer",     false },
        { "unsupported_wall_last",         false },
        { "sparse_infill_density",         "15%" },
    });
    return config;
}

// Length of every overhang perimeter path on the layer at `print_z`, loops and open extrusions alike.
double overhang_length_at(const Print &print, double print_z)
{
    double len = 0.;
    const auto add_entity = [&len](const ExtrusionEntity *entity, auto &&self) -> void {
        const auto add_paths = [&len](const ExtrusionPaths &paths) {
            for (const ExtrusionPath &path : paths)
                if (path.role() == erOverhangPerimeter)
                    len += path.length();
        };
        if (const auto *coll = dynamic_cast<const ExtrusionEntityCollection*>(entity)) {
            for (const ExtrusionEntity *child : coll->entities)
                self(child, self);
        } else if (const auto *loop = dynamic_cast<const ExtrusionLoop*>(entity)) {
            add_paths(loop->paths);
        } else if (const auto *multi = dynamic_cast<const ExtrusionMultiPath*>(entity)) {
            add_paths(multi->paths);
        } else if (const auto *path = dynamic_cast<const ExtrusionPath*>(entity)) {
            if (path->role() == erOverhangPerimeter)
                len += path->length();
        }
    };

    for (const Layer *layer : print.objects().front()->layers()) {
        if (std::abs(layer->print_z - print_z) > EPSILON)
            continue;
        for (const LayerRegion *region : layer->regions())
            add_entity(&region->perimeters, add_entity);
    }
    return len;
}

} // namespace

// A sliver the wall generator prints nothing for holds nothing up, so it cannot be what decides that the
// wall above it is not an overhang. The rib under the slab is the only thing that edge of the slab could
// rest on: below the threshold of the active generator the slab has to come out exactly as it does with
// no rib at all, and the last check is the control - a rib the generator does print anchors that wall,
// without which the first check would hold for want of any sensitivity to the rib.
TEST_CASE("A lower layer sliver too thin to print does not support the wall above it", "[Perimeters]")
{
    const char *wall_generator   = GENERATE("classic", "arachne");
    const bool  detect_thin_wall = GENERATE(true, false);
    CAPTURE(wall_generator, detect_thin_wall);

    auto overhang_for = [wall_generator, detect_thin_wall](double rib_width) {
        Print print;
        Model model;
        slab_over_rib(print, model, rib_width, printable_rib_config(wall_generator, detect_thin_wall));
        print.process();
        REQUIRE_FALSE(print.objects().empty());
        return overhang_length_at(print, slab_first_layer_z);
    };

    const double no_rib      = overhang_for(0.);
    const double unprintable = overhang_for(unprintable_rib);
    const double printable   = overhang_for(printable_rib);

    // Only where the slab meets the tower is it held up from below, so both of its 20mm walls overhang.
    REQUIRE(no_rib > scale_(30.));
    CHECK_THAT(unprintable, Catch::Matchers::WithinAbs(no_rib, scale_(1.)));
    // A rib that does get printed takes the 20mm outer wall running along it out of the overhangs.
    CHECK(printable < no_rib - scale_(15.));
}

namespace {

// Every setting the fuzzy skin assertions below depend on.
DynamicPrintConfig fuzzy_skin_config(const char *wall_generator)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "wall_generator",             wall_generator },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        // One wall, so every wall point along the long sides belongs to the fuzzed outer wall.
        { "wall_loops",                 1 },
        { "fuzzy_skin",                 "external" },
        { "fuzzy_skin_noise_type",      "classic" },
        { "fuzzy_skin_thickness",       0.3 },
        { "fuzzy_skin_point_distance",  0.8 },
    });
    return config;
}

// How far the wall points over the middle 60% of the layer's length stray across its width, worst side.
// A negative result means there is no layer at `print_z`.
double mid_span_wall_spread(const Print &print, double print_z)
{
    for (const Layer *layer : print.objects().front()->layers()) {
        if (std::abs(layer->print_z - print_z) > 1e-4)
            continue;
        const BoundingBox bbox  = get_extents(layer->lslices);
        const coord_t     x_min = bbox.min.x() + bbox.size().x() / 5;
        const coord_t     x_max = bbox.max.x() - bbox.size().x() / 5;
        Points            points;
        for (const LayerRegion *region : layer->regions())
            region->perimeters.collect_points(points);
        coord_t spread = 0;
        for (const bool south : { true, false }) {
            coord_t lo = bbox.max.y(), hi = bbox.min.y();
            for (const Point &p : points)
                if (p.x() > x_min && p.x() < x_max && (p.y() < bbox.center().y()) == south) {
                    lo = std::min(lo, p.y());
                    hi = std::max(hi, p.y());
                }
            spread = std::max(spread, hi - lo);
        }
        return unscale<double>(spread);
    }
    return -1.;
}

} // namespace

// TestMesh::bridge is a 50x10mm deck from z=5 to z=8 on two 5mm-wide pillars, leaving a 40mm span. The deck's
// first layer (print_z 5.2) crosses the span unsupported; the layers above it rest on the deck.
TEST_CASE("Fuzzy skin leaves the walls of a bridge smooth", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    Print print;
    init_and_process_print({ TestMesh::bridge }, print, fuzzy_skin_config(wall_generator));
    REQUIRE_FALSE(print.objects().empty());

    // Control: one deck layer up the same walls rest on the deck, so they are fuzzed.
    CHECK(mid_span_wall_spread(print, 5.6) > 0.1);
    // Over the unsupported span the walls stay straight.
    const double bridged = mid_span_wall_spread(print, 5.2);
    CHECK(bridged >= 0.);
    CHECK(bridged < 0.001);
}

// One object: a 20x20x3mm block on the bed and a second one floating above it from z=5 to z=8. The layers in
// the gap are empty, so the floating block's first layer (print_z 5.2) has a layer below it with nothing
// printed on it; the layers above rest on the floating block.
TEST_CASE("Fuzzy skin leaves the walls over an empty layer smooth", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    TriangleMesh mesh     = make_cube(20., 20., 3.);
    TriangleMesh floating = make_cube(20., 20., 3.);
    floating.translate(0.f, 0.f, 5.f);
    mesh.merge(floating);

    Print print;
    init_and_process_print({ mesh }, print, fuzzy_skin_config(wall_generator));
    REQUIRE_FALSE(print.objects().empty());

    // Control: one layer up the walls rest on the floating block, so they are fuzzed.
    CHECK(mid_span_wall_spread(print, 5.6) > 0.1);
    // Nothing is printed under the first floating layer, so its walls stay straight.
    const double floating_first_layer = mid_span_wall_spread(print, 5.2);
    CHECK(floating_first_layer >= 0.);
    CHECK(floating_first_layer < 0.001);
}

namespace {

// A 20x20x5mm square tube whose walls are `wall` mm thick, except the far one at `far_wall` mm.
Print &square_tube(Print &print, Model &model, const DynamicPrintConfig &config, double wall, double far_wall)
{
    ModelObject *object = model.add_object();
    object->name = "square_tube.stl";
    object->add_volume(make_cube(20., 20., 5.), ModelVolumeType::MODEL_PART, false);
    TriangleMesh cavity = make_cube(20. - 2. * wall, 20. - wall - far_wall, 5.);
    cavity.translate(float(wall), float(wall), 0.f);
    object->add_volume(std::move(cavity), ModelVolumeType::NEGATIVE_VOLUME, false);
    object->add_instance();
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    print.process();
    return print;
}

// Every setting the wall thicknesses below are measured against. With these widths the two outer walls of
// a 0.8mm wall touch, a 1mm wall leaves a gap between them for gap fill, and an inner wall needs about 1.5mm.
// Both one wall options are on, so the first and the last layer have a single wall whatever wall_loops asks.
DynamicPrintConfig hole_direction_config(int wall_loops, const char *wall_direction)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "wall_generator",             "classic" },
        { "wall_direction",             wall_direction },
        { "wall_loops",                 wall_loops },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "outer_wall_line_width",      0.42 },
        { "inner_wall_line_width",      0.45 },
        { "detect_thin_wall",           false },
        { "filter_out_gap_fill",        0 },
        { "top_shell_layers",           3 },
        { "bottom_shell_layers",        3 },
        { "only_one_wall_top",          true },
        { "only_one_wall_first_layer",  true },
        { "overhang_reverse",           false },
        { "sparse_infill_density",      "15%" },
    });
    return config;
}

// The outer walls of a layer, contours and holes apart, and how many inner walls and gap fills it has.
struct WallDirections {
    std::vector<bool> contours_ccw;
    std::vector<bool> holes_ccw;
    int               inner_walls = 0;
    size_t            gap_fills   = 0;
};

std::vector<WallDirections> wall_directions(const Print &print)
{
    std::vector<WallDirections> out;
    for (const Layer *layer : print.objects().front()->layers()) {
        WallDirections &walls = out.emplace_back();
        for (const LayerRegion *region : layer->regions()) {
            walls.gap_fills += region->thin_fills.flatten().entities.size();
            for (const ExtrusionEntity *entity : region->perimeters.flatten().entities) {
                if (! entity->is_loop())
                    continue;
                const ExtrusionLoop *loop = static_cast<const ExtrusionLoop*>(entity);
                if (loop->inset_idx > 0)
                    ++ walls.inner_walls;
                else
                    (loop->loop_role() == elrHole ? walls.holes_ccw : walls.contours_ccw).push_back(loop->polygon().is_counter_clockwise());
            }
        }
    }
    return out;
}

} // namespace

// Holes run against the wall direction, so the inside of a hole keeps its direction on the layers where the
// hole opens into the contour. That holds on every layer, the single wall ones included, as soon as anything
// fits beside the outer wall of the hole: infill, an inner wall, or only gap fill. The 1mm tube with a 3mm far
// side is the shape that used to flip, where the far side has an inner wall on most layers and gap fill runs
// around the rest.
TEST_CASE("Holes run against the wall direction", "[Perimeters]")
{
    const auto [wall, far_wall] = GENERATE(std::make_pair(7., 7.), std::make_pair(1., 1.), std::make_pair(1., 3.));
    const int   wall_loops      = GENERATE(1, 2);
    const char *wall_direction  = GENERATE("ccw", "cw");
    CAPTURE(wall, far_wall, wall_loops, wall_direction);

    Print print;
    Model model;
    square_tube(print, model, hole_direction_config(wall_loops, wall_direction), wall, far_wall);
    const std::vector<WallDirections> layers = wall_directions(print);
    // 5mm at 0.2mm layers.
    REQUIRE(layers.size() == 25);
    // Without gap fill between the outer walls the thin tubes would test the case below instead.
    if (wall < 2.)
        REQUIRE(layers[layers.size() / 2].gap_fills > 0);

    const bool ccw = std::string(wall_direction) == "ccw";
    for (size_t i = 0; i < layers.size(); ++ i) {
        CAPTURE(i);
        REQUIRE(layers[i].contours_ccw.size() == 1);
        REQUIRE(layers[i].holes_ccw.size() == 1);
        CHECK(layers[i].contours_ccw.front() == ccw);
        CHECK(layers[i].holes_ccw.front() == ! ccw);
    }
}

// A hole whose outer wall touches the contour's all around, with nothing between them, runs with the contour
// on every layer, so the two walls of a thin tube are laid side by side in the same direction.
TEST_CASE("A hole whose outer wall touches the contour's runs with it", "[Perimeters]")
{
    const int   wall_loops     = GENERATE(1, 2);
    const char *wall_direction = GENERATE("ccw", "cw");
    CAPTURE(wall_loops, wall_direction);

    Print print;
    Model model;
    square_tube(print, model, hole_direction_config(wall_loops, wall_direction), 0.8, 0.8);
    const std::vector<WallDirections> layers = wall_directions(print);
    REQUIRE(layers.size() == 25);
    // Nothing fits between the two outer walls.
    REQUIRE(layers[layers.size() / 2].gap_fills == 0);
    REQUIRE(layers[layers.size() / 2].inner_walls == 0);

    const bool ccw = std::string(wall_direction) == "ccw";
    for (size_t i = 0; i < layers.size(); ++ i) {
        CAPTURE(i);
        REQUIRE(layers[i].contours_ccw.size() == 1);
        REQUIRE(layers[i].holes_ccw.size() == 1);
        CHECK(layers[i].contours_ccw.front() == ccw);
        CHECK(layers[i].holes_ccw.front() == ccw);
    }
}

namespace {

// The outer radius of round_tube().
const double tube_radius = 11.5;

// Every setting the tube walls below are measured against. With 0.5mm walls a 1mm tube wall holds only the two
// outer walls, touching, and every further 0.5mm makes room for one more inner wall.
DynamicPrintConfig tube_config(const char *wall_generator, int wall_loops)
{
    DynamicPrintConfig config = DynamicPrintConfig::full_print_config();
    config.set_deserialize_strict({
        { "wall_generator",             wall_generator },
        { "wall_loops",                 wall_loops },
        { "wall_sequence",              "inner wall/outer wall" },
        { "wall_direction",             "ccw" },
        { "layer_height",               0.2 },
        { "initial_layer_print_height", 0.2 },
        { "nozzle_diameter",            "0.4" },
        { "outer_wall_line_width",      0.5 },
        { "inner_wall_line_width",      0.5 },
        { "precise_outer_wall",         true },
        { "detect_thin_wall",           false },
        { "only_one_wall_top",          false },
        { "only_one_wall_first_layer",  false },
        { "brim_type",                  "no_brim" },
        { "detect_overhang_wall",       true },
        { "overhang_reverse",           false },
        { "overhang_reverse_threshold", "0%" },
    });
    return config;
}

// A 2mm tall round tube whose wall is `wall` mm thick.
Print &round_tube(Print &print, Model &model, const DynamicPrintConfig &config, double wall)
{
    ModelObject *object = model.add_object();
    object->name = "round_tube.stl";
    object->add_volume(make_cylinder(tube_radius, 2.), ModelVolumeType::MODEL_PART, false);
    object->add_volume(make_cylinder(tube_radius - wall, 2.), ModelVolumeType::NEGATIVE_VOLUME, false);
    object->add_instance();
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    print.process();
    return print;
}

// The side of the tube wall a wall loop lies on. The centre is the middle of the tube wall, where Arachne lays the
// inner wall both sides share when the tube wall is too narrow for a pair of them.
enum class TubeSide { Contour, Hole, Centre };

struct TubeLoop {
    TubeSide side;
    int      inset;
    bool     ccw;
};

// The wall loops of every layer of round_tube() in extrusion order.
std::vector<std::vector<TubeLoop>> tube_loops(const Print &print, double wall)
{
    const double centre = tube_radius - 0.5 * wall;
    std::vector<std::vector<TubeLoop>> out;
    for (const Layer *layer : print.objects().front()->layers()) {
        const Vec2d axis = get_extents(layer->lslices).center().cast<double>();
        std::vector<TubeLoop> &loops = out.emplace_back();
        for (const LayerRegion *region : layer->regions())
            for (const ExtrusionEntity *entity : region->perimeters.flatten().entities) {
                if (! entity->is_loop())
                    continue;
                const ExtrusionLoop *loop    = static_cast<const ExtrusionLoop*>(entity);
                const Polygon        polygon = loop->polygon();
                double               radius  = 0.;
                for (const Point &p : polygon.points)
                    radius += unscaled<double>((p.cast<double>() - axis).norm());
                radius /= double(polygon.points.size());
                const TubeSide side = radius > centre + 0.1 ? TubeSide::Contour : radius < centre - 0.1 ? TubeSide::Hole : TubeSide::Centre;
                loops.push_back({ side, loop->inset_idx, polygon.is_counter_clockwise() });
            }
    }
    return out;
}

// The insets one side of a wall is printed in, given its deepest inset: inside out for Inner/Outer, outside in for
// Outer/Inner, and for Inner/Outer/Inner the third wall onwards inside out, then the outer wall, then the first inner
// wall. Inner/Outer/Inner prints its first layer Inner/Outer, and outside in when there is no third wall.
std::vector<int> wall_sequence_insets(const std::string &wall_sequence, bool first_layer, int deepest)
{
    std::vector<int> insets;
    if (wall_sequence == "inner wall/outer wall" || (wall_sequence == "inner-outer-inner wall" && first_layer)) {
        for (int inset = deepest; inset >= 0; -- inset)
            insets.push_back(inset);
    } else if (wall_sequence == "outer wall/inner wall" || deepest < 2) {
        for (int inset = 0; inset <= deepest; ++ inset)
            insets.push_back(inset);
    } else {
        for (int inset = deepest; inset >= 2; -- inset)
            insets.push_back(inset);
        insets.push_back(0);
        insets.push_back(1);
    }
    return insets;
}

// Whether a wall of round_tube() runs with the contour: all but the walls of the hole, and those too when the hole
// is a thin wall hole, its outer wall touching the contour's with nothing between them.
bool runs_with_contour(const TubeLoop &loop, bool thin_wall_hole)
{
    return loop.side != TubeSide::Hole || thin_wall_hole;
}

// The insets of the walls on one side of a round_tube() layer, the shared centre line included, in extrusion order.
std::vector<int> side_insets(const std::vector<TubeLoop> &loops, TubeSide side)
{
    std::vector<int> insets;
    for (const TubeLoop &loop : loops)
        if (loop.side == side || loop.side == TubeSide::Centre)
            insets.push_back(loop.inset);
    return insets;
}

// The walls of a round_tube() layer in extrusion order, as side and inset: "c0 c1 h0 h1" is the contour's outer wall,
// then its first inner wall, then the same for the hole, and "m" marks the wall in the middle both sides share.
std::string wall_order(const std::vector<TubeLoop> &loops)
{
    std::string out;
    for (const TubeLoop &loop : loops)
        out += std::string(out.empty() ? "" : " ") + (loop.side == TubeSide::Contour ? "c" : loop.side == TubeSide::Hole ? "h" : "m") +
               std::to_string(loop.inset);
    return out;
}

} // namespace

// Each side of a tube wall prints its walls in the order the wall sequence asks for, from two walls a side up to
// four. The inner wall Arachne lays in the middle of a wall too narrow for a pair of them is an inner wall of both
// sides; Classic fills that middle with gap fill instead, so it has one wall less a side there.
TEST_CASE("Each side of a tube wall prints its walls in the wall sequence order", "[Perimeters]")
{
    struct TubeWall {
        double wall;
        int    wall_loops;
        // Walls a side, a shared inner wall included.
        int    arachne_walls;
        int    classic_walls;
    };
    const TubeWall tube = GENERATE(values<TubeWall>({
        { 1.5, 3, 2, 1 }, { 2.0, 2, 2, 2 }, { 2.5, 3, 3, 2 }, { 3.0, 3, 3, 3 }, { 4.0, 4, 4, 4 } }));
    const char       *wall_generator = GENERATE("classic", "arachne");
    const std::string wall_sequence  = GENERATE("inner wall/outer wall", "outer wall/inner wall", "inner-outer-inner wall");
    CAPTURE(tube.wall, tube.wall_loops, wall_generator, wall_sequence);

    DynamicPrintConfig config = tube_config(wall_generator, tube.wall_loops);
    config.set_deserialize_strict("wall_sequence", wall_sequence);
    Print print;
    Model model;
    round_tube(print, model, config, tube.wall);
    const std::vector<std::vector<TubeLoop>> layers = tube_loops(print, tube.wall);
    // 2mm at 0.2mm layers.
    REQUIRE(layers.size() == 10);

    const int walls = std::string(wall_generator) == "arachne" ? tube.arachne_walls : tube.classic_walls;
    for (size_t i = 0; i < layers.size(); ++ i) {
        for (const TubeSide side : { TubeSide::Contour, TubeSide::Hole }) {
            const bool contour_side = side == TubeSide::Contour;
            CAPTURE(i, contour_side);
            const std::vector<int> insets = side_insets(layers[i], side);
            REQUIRE(int(insets.size()) == walls);
            CHECK(insets == wall_sequence_insets(wall_sequence, i == 0, walls - 1));
        }
    }
}

// The outer wall of a thin wall hole touches the contour's with nothing between them. The hole is printed first, so
// the contour leans on it, unless the wall sequence puts the outer walls first.
TEST_CASE("A thin wall hole is printed before the contour unless the outer walls go first", "[Perimeters]")
{
    const char       *wall_generator = GENERATE("classic", "arachne");
    const std::string wall_sequence  = GENERATE("inner wall/outer wall", "outer wall/inner wall", "inner-outer-inner wall");
    CAPTURE(wall_generator, wall_sequence);

    DynamicPrintConfig config = tube_config(wall_generator, 3);
    config.set_deserialize_strict("wall_sequence", wall_sequence);
    Print print;
    Model model;
    round_tube(print, model, config, 1.);
    const std::vector<std::vector<TubeLoop>> layers = tube_loops(print, 1.);
    REQUIRE(layers.size() == 10);

    const TubeSide first = wall_sequence == "outer wall/inner wall" ? TubeSide::Contour : TubeSide::Hole;
    for (size_t i = 0; i < layers.size(); ++ i) {
        CAPTURE(i);
        REQUIRE(layers[i].size() == 2);
        REQUIRE(layers[i][0].side != layers[i][1].side);
        CHECK(layers[i].front().side == first);
    }
}

// A 1.5mm tube wall leaves Inner/Outer/Inner no third wall to sandwich, only the inner wall Arachne lays in the middle
// for both sides, or Classic's gap fill. Past the first layer it prints the hole first, then the contour, then the
// middle.
TEST_CASE("Inner/Outer/Inner prints the hole of a narrow tube wall first and the middle last", "[Perimeters]")
{
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(wall_generator);

    DynamicPrintConfig config = tube_config(wall_generator, 3);
    config.set_deserialize_strict("wall_sequence", "inner-outer-inner wall");
    Print print;
    Model model;
    round_tube(print, model, config, 1.5);
    const std::vector<std::vector<TubeLoop>> layers = tube_loops(print, 1.5);
    REQUIRE(layers.size() == 10);

    // Classic's gap fill is not a wall loop, and goes after the walls.
    const std::string expected = std::string(wall_generator) == "arachne" ? "h0 c0 m1" : "h0 c0";
    for (size_t i = 1; i < layers.size(); ++ i) {
        CAPTURE(i);
        CHECK(wall_order(layers[i]) == expected);
    }
}

namespace {

// Two 12mm radius cylinders 14mm apart, 2mm tall, with a round hole in the middle 1mm short of the waist on either
// side. At the waist the two outer walls touch with nothing between them, so each inner wall turns there and runs back
// along the other outer wall: an inner wall of both the contour and the hole.
Print &pinched_tube(Print &print, Model &model, const DynamicPrintConfig &config)
{
    ModelObject *object = model.add_object();
    object->name = "pinched_tube.stl";
    for (const float y : { 7.f, -7.f }) {
        TriangleMesh lobe = make_cylinder(12., 2.);
        lobe.translate(0.f, y, 0.f);
        object->add_volume(std::move(lobe), ModelVolumeType::MODEL_PART, false);
    }
    // The waist is sqrt(12^2 - 7^2) = 9.75mm from the centre.
    object->add_volume(make_cylinder(8.75, 2.), ModelVolumeType::NEGATIVE_VOLUME, false);
    object->add_instance();
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    print.process();
    return print;
}

} // namespace

// The inner walls the contour and the hole share go after both outer walls, and the walls beyond them before, so the
// hole's outer wall is sandwiched like the contour's instead of being printed last.
TEST_CASE("Inner/Outer/Inner prints both outer walls of a pinched wall before the inner walls they share", "[Perimeters]")
{
    DynamicPrintConfig config = tube_config("arachne", 3);
    config.set_deserialize_strict("wall_sequence", "inner-outer-inner wall");
    Print print;
    Model model;
    pinched_tube(print, model, config);
    const auto layers = print.objects().front()->layers();
    // 2mm at 0.2mm layers.
    REQUIRE(layers.size() == 10);

    // The first layer is printed Inner/Outer.
    for (size_t i = 1; i < layers.size(); ++ i) {
        CAPTURE(i);
        // The inset of each wall in extrusion order, and where the two outer walls are.
        std::vector<int> insets;
        int              contour = -1;
        int              hole    = -1;
        for (const LayerRegion *region : layers[i]->regions())
            for (const ExtrusionEntity *entity : region->perimeters.flatten().entities) {
                if (entity->inset_idx == 0 && entity->is_loop())
                    (static_cast<const ExtrusionLoop*>(entity)->loop_role() & elrHole ? hole : contour) = int(insets.size());
                insets.push_back(int(entity->inset_idx));
            }
        REQUIRE(contour >= 0);
        REQUIRE(hole >= 0);
        REQUIRE(std::count(insets.begin(), insets.end(), 1) > 0);
        REQUIRE(std::count(insets.begin(), insets.end(), 2) > 0);
        const int first_outer = std::min(contour, hole);
        const int last_outer  = std::max(contour, hole);
        CHECK(last_outer == first_outer + 1);
        for (int k = 0; k < int(insets.size()); ++ k) {
            CAPTURE(k, insets[k]);
            if (insets[k] >= 2)
                CHECK(k < first_outer);
            else if (insets[k] == 1)
                CHECK(k > last_outer);
        }
    }
}

namespace {

// A 24x24x2mm slab with a round hole of 3mm radius, and a 2mm wide collar around the hole rising to 4mm. On the slab's
// last layer the collar leaves a band around the hole that is not top surface, wide enough for three walls.
Print &collar_slab(Print &print, Model &model, const DynamicPrintConfig &config)
{
    ModelObject *object = model.add_object();
    object->name = "collar_slab.stl";
    TriangleMesh slab = make_cube(24., 24., 2.);
    slab.translate(-12.f, -12.f, 0.f);
    object->add_volume(std::move(slab), ModelVolumeType::MODEL_PART, false);
    object->add_volume(make_cylinder(5., 4.), ModelVolumeType::MODEL_PART, false);
    object->add_volume(make_cylinder(3., 4.), ModelVolumeType::NEGATIVE_VOLUME, false);
    object->add_instance();
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    print.process();
    return print;
}

// A 6mm radius cup, 3mm tall, with a 2mm wall and a 1.2mm floor. On the floor's last layer the cup's wall is a band
// beside the floor's top surface, wide enough for three walls inside the cup's outer wall.
Print &floored_cup(Print &print, Model &model, const DynamicPrintConfig &config)
{
    ModelObject *object = model.add_object();
    object->name = "floored_cup.stl";
    object->add_volume(make_cylinder(6., 3.), ModelVolumeType::MODEL_PART, false);
    TriangleMesh inside = make_cylinder(4., 3.);
    inside.translate(0.f, 0.f, 1.2f);
    object->add_volume(std::move(inside), ModelVolumeType::NEGATIVE_VOLUME, false);
    object->add_instance();
    object->ensure_on_bed();

    print.auto_assign_extruders(object);
    print.apply(model, config);
    print.validate();
    print.set_status_silent();
    print.process();
    return print;
}

} // namespace

// With only one wall on top and no top surface expansion, the inner walls of a layer with a top surface are generated in
// the band left beside it, starting from both of its edges. The wall along the top surface is still the third wall from
// the outer wall, so every wall sequence orders it by that depth: Inner/Outer prints it before the first inner wall,
// Outer/Inner after it, and Inner/Outer/Inner before the outer wall, with the first inner wall after it. Checked for a
// hole's outer wall beside a top surface (collar_slab) and for a contour beside one (floored_cup).
TEST_CASE("Walls beside a top surface keep their order by depth with only one wall on top", "[Perimeters]")
{
    const std::string shape         = GENERATE("hole", "contour");
    const std::string wall_sequence = GENERATE("inner wall/outer wall", "outer wall/inner wall", "inner-outer-inner wall");
    CAPTURE(shape, wall_sequence);
    DynamicPrintConfig config = tube_config("arachne", 3);
    config.set_deserialize_strict({
        { "wall_sequence",         wall_sequence },
        { "only_one_wall_top",     true },
        { "top_shell_layers",      3 },
        { "top_surface_density",   "100%" },
        { "top_surface_expansion", 0. },
    });
    Print print;
    Model model;
    if (shape == "hole")
        collar_slab(print, model, config);
    else
        floored_cup(print, model, config);

    // The slab's last layer at 2mm, or the floor's at 1.2mm. The walls around the axis as their mean distance from it, in
    // extrusion order.
    const double print_z = shape == "hole" ? 2. : 1.2;
    const Layer *layer   = nullptr;
    for (const Layer *l : print.objects().front()->layers())
        if (std::abs(l->print_z - print_z) < EPSILON)
            layer = l;
    REQUIRE(layer != nullptr);
    std::vector<double> radii;
    int                 outer = -1;
    for (const LayerRegion *region : layer->regions())
        for (const ExtrusionEntity *entity : region->perimeters.flatten().entities) {
            const Polyline polyline = entity->as_polyline();
            double         radius   = 0.;
            for (const Point &p : polyline.points)
                radius += unscaled<double>(p.cast<double>().norm());
            radius /= double(polyline.points.size());
            if (radius > 8.)
                continue; // the slab's own walls
            if (entity->inset_idx == 0)
                outer = int(radii.size());
            radii.push_back(radius);
        }
    REQUIRE(outer >= 0);
    // With 0.5mm walls the first inner wall is about 0.5mm from the outer wall, the third wall about 1mm. The positions
    // in extrusion order of the first inner walls and of the third walls and beyond.
    std::vector<int> first_inner;
    std::vector<int> third_wall;
    for (int k = 0; k < int(radii.size()); ++ k)
        if (k != outer)
            (std::abs(radii[k] - radii[outer]) > 0.75 ? third_wall : first_inner).push_back(k);
    CAPTURE(radii, outer);
    REQUIRE(! first_inner.empty());
    REQUIRE(! third_wall.empty());
    if (wall_sequence == "inner wall/outer wall") {
        CHECK(third_wall.back() < first_inner.front());
        CHECK(first_inner.back() < outer);
    } else if (wall_sequence == "outer wall/inner wall") {
        CHECK(outer < first_inner.front());
        CHECK(first_inner.back() < third_wall.front());
    } else {
        CHECK(third_wall.back() < outer);
        CHECK(outer < first_inner.front());
    }
}

// The contour's walls run in the wall direction and the hole's against it, except that the walls of a thin wall
// hole run with the contour, as does the inner wall Arachne shares between both sides of a 1.5mm tube wall.
TEST_CASE("Tube walls run in the wall direction and hole walls against it", "[Perimeters]")
{
    const double      wall           = GENERATE(1.0, 1.5, 2.0, 3.0);
    const char       *wall_generator = GENERATE("classic", "arachne");
    const std::string wall_direction = GENERATE("ccw", "cw");
    CAPTURE(wall, wall_generator, wall_direction);

    DynamicPrintConfig config = tube_config(wall_generator, 3);
    config.set_deserialize_strict("wall_direction", wall_direction);
    Print print;
    Model model;
    round_tube(print, model, config, wall);
    const std::vector<std::vector<TubeLoop>> layers = tube_loops(print, wall);
    REQUIRE(layers.size() == 10);

    const bool thin_wall_hole = wall == 1.;
    for (size_t i = 0; i < layers.size(); ++ i) {
        CAPTURE(i);
        REQUIRE(std::any_of(layers[i].begin(), layers[i].end(), [](const TubeLoop &loop) { return loop.side == TubeSide::Contour; }));
        REQUIRE(std::any_of(layers[i].begin(), layers[i].end(), [](const TubeLoop &loop) { return loop.side == TubeSide::Hole; }));
        for (const TubeLoop &loop : layers[i]) {
            CAPTURE(int(loop.side), loop.inset);
            CHECK(loop.ccw == (runs_with_contour(loop, thin_wall_hole) == (wall_direction == "ccw")));
        }
    }
}

// Reverse on even with no threshold reverses every wall of every other layer, or only the inner walls when it is
// restricted to them, and leaves the order of the walls alone.
TEST_CASE("Reverse on even reverses the tube walls of every other layer", "[Perimeters]")
{
    const double wall                  = GENERATE(1.0, 1.5, 3.0);
    const char  *wall_generator        = GENERATE("classic", "arachne");
    const bool   reverse_internal_only = GENERATE(false, true);
    CAPTURE(wall, wall_generator, reverse_internal_only);

    auto slice = [&](bool overhang_reverse) {
        DynamicPrintConfig config = tube_config(wall_generator, 3);
        config.set_deserialize_strict({
            { "overhang_reverse",               overhang_reverse },
            { "overhang_reverse_internal_only", reverse_internal_only },
        });
        Print print;
        Model model;
        round_tube(print, model, config, wall);
        return tube_loops(print, wall);
    };
    const std::vector<std::vector<TubeLoop>> plain    = slice(false);
    const std::vector<std::vector<TubeLoop>> reversed = slice(true);
    REQUIRE(plain.size() == 10);
    REQUIRE(reversed.size() == plain.size());

    for (size_t i = 0; i < plain.size(); ++ i) {
        CAPTURE(i);
        REQUIRE(reversed[i].size() == plain[i].size());
        for (size_t j = 0; j < plain[i].size(); ++ j) {
            CAPTURE(j);
            CHECK(reversed[i][j].side == plain[i][j].side);
            CHECK(reversed[i][j].inset == plain[i][j].inset);
            const bool flips = i % 2 == 1 && (! reverse_internal_only || plain[i][j].inset > 0);
            CHECK(reversed[i][j].ccw == (plain[i][j].ccw != flips));
        }
    }
}

namespace {

DynamicPrintConfig brim_tube_config(const char *wall_generator, const std::string &wall_sequence, const char *brim_type, double brim_width)
{
    DynamicPrintConfig config = tube_config(wall_generator, 3);
    config.set_deserialize_strict({
        { "wall_sequence", wall_sequence },
        { "brim_type",     brim_type },
        { "brim_width",    brim_width },
    });
    return config;
}

} // namespace

// A brim against the outer walls makes the first layer print them first, whatever the wall sequence, so the brim runs
// straight on into the outer wall: each side of the tube wall outside in, and the contour before a thin wall hole.
// Brims that may leave the outer walls bare keep the wall sequence, and so do the layers above.
TEST_CASE("A brim against the outer walls makes the first layer print them first", "[Perimeters]")
{
    struct Brim {
        const char *type;
        double      width;
        bool        outer_walls_first;
    };
    const Brim brim = GENERATE(values<Brim>({
        { "no_brim", 5., false }, { "inner_only", 5., false }, { "auto_brim", 5., false }, { "outer_only", 0., false },
        { "outer_only", 5., true }, { "outer_and_inner", 5., true }, { "leading_edge_only", 5., true } }));
    const double      wall           = GENERATE(1.0, 3.0);
    const char       *wall_generator = GENERATE("classic", "arachne");
    const std::string wall_sequence  = GENERATE("inner wall/outer wall", "inner-outer-inner wall");
    CAPTURE(brim.type, brim.width, wall, wall_generator, wall_sequence);

    Print print;
    Model model;
    round_tube(print, model, brim_tube_config(wall_generator, wall_sequence, brim.type, brim.width), wall);
    const std::vector<std::vector<TubeLoop>> layers = tube_loops(print, wall);
    REQUIRE(layers.size() == 10);

    // The thin wall hole has its outer wall a side, the 3mm tube wall three walls a side.
    const size_t walls = wall == 1. ? 1 : 3;
    for (const size_t i : { size_t(0), size_t(1) }) {
        const bool outer_walls_first = brim.outer_walls_first && i == 0;
        for (const TubeSide side : { TubeSide::Contour, TubeSide::Hole }) {
            const bool contour_side = side == TubeSide::Contour;
            CAPTURE(i, contour_side);
            const std::vector<int> insets = side_insets(layers[i], side);
            REQUIRE(insets.size() == walls);
            CHECK(insets == wall_sequence_insets(outer_walls_first ? "outer wall/inner wall" : wall_sequence, i == 0, int(walls) - 1));
        }
        if (wall == 1.)
            CHECK(layers[i].front().side == (outer_walls_first ? TubeSide::Contour : TubeSide::Hole));
    }
}

// Changing the brim of a sliced print regenerates the walls when the first layer's wall order changes with it, so
// the print gets the walls a slice from scratch with the new brim gets.
TEST_CASE("Changing the brim updates the wall order of the first layer", "[Perimeters]")
{
    struct BrimChange {
        const char *from_type;
        double      from_width;
        const char *to_type;
        double      to_width;
    };
    const BrimChange change = GENERATE(values<BrimChange>({
        { "outer_only", 0., "outer_only", 5. }, { "outer_only", 5., "outer_only", 0. },
        { "no_brim", 5., "outer_and_inner", 5. }, { "outer_and_inner", 5., "inner_only", 5. } }));
    const char *wall_generator = GENERATE("classic", "arachne");
    CAPTURE(change.from_type, change.from_width, change.to_type, change.to_width, wall_generator);

    const std::string wall_sequence = "inner wall/outer wall";
    Print print;
    Model model;
    round_tube(print, model, brim_tube_config(wall_generator, wall_sequence, change.from_type, change.from_width), 3.);
    const std::string before = wall_order(tube_loops(print, 3.).front());
    print.apply(model, brim_tube_config(wall_generator, wall_sequence, change.to_type, change.to_width));
    print.process();
    const std::string after = wall_order(tube_loops(print, 3.).front());

    Print fresh_print;
    Model fresh_model;
    round_tube(fresh_print, fresh_model, brim_tube_config(wall_generator, wall_sequence, change.to_type, change.to_width), 3.);
    const std::string fresh = wall_order(tube_loops(fresh_print, 3.).front());

    // The change does turn the first layer around.
    REQUIRE(before != fresh);
    CHECK(after == fresh);
}

namespace {

DynamicPrintConfig overhang_overlap_config(bool thick_bridges = false)
{
    DynamicPrintConfig config = base_config("arachne");
    config.set_deserialize_strict({
        {"gcode_comments", true}, // Match init_print when reapplying the config.
        {"nozzle_diameter", "0.4"}, {"outer_wall_line_width", 0.42}, {"inner_wall_line_width", 0.42},
        {"wall_sequence", "inner wall/outer wall"}, {"wall_distribution_count", 1},
        {"min_bead_width", "85%"}, {"min_feature_size", "25%"},
        {"detect_overhang_wall", true}, {"overhang_wall_overlap", "0%"},
        {"overhang_wall_overlap_start", "25%"}, {"overhang_wall_overlap_full", "75%"},
        {"thick_bridges", thick_bridges}, {"bridge_flow", 1.0},
        {"precise_outer_wall", false}, {"extra_perimeters_on_overhangs", false}, {"alternate_extra_wall", false},
        {"overhang_reverse", false}, {"unsupported_wall_last", false}, {"fuzzy_skin", "disabled_fuzzy"},
        {"enable_support", false}, {"raft_layers", 0},
        {"top_shell_layers", 0}, {"bottom_shell_layers", 0}, {"sparse_infill_density", "0%"},
    });
    return config;
}

TriangleMesh sheared_block(TriangleMesh block, double x_slope, double y_slope)
{
    Transform3d shear = Transform3d::Identity();
    shear.matrix()(0, 2) = x_slope;
    shear.matrix()(1, 2) = y_slope;
    block.transform(shear);
    return block;
}

// In these single-contour parts the first inner wall is a loop. An odd
// center line on the rib is a separate open path and must not be sampled.
const ExtrusionLoop &first_inner_loop(const Layer &layer)
{
    const ExtrusionLoop *match = nullptr;
    const auto visit = [&match](const ExtrusionEntity &entity, auto &&self) -> void {
        if (const auto *collection = dynamic_cast<const ExtrusionEntityCollection *>(&entity)) {
            for (const ExtrusionEntity *child : collection->entities)
                self(*child, self);
        } else if (const auto *loop = dynamic_cast<const ExtrusionLoop *>(&entity); loop && loop->inset_idx == 1) {
            REQUIRE(match == nullptr);
            match = loop;
        }
    };
    for (const LayerRegion *region : layer.regions())
        visit(region->perimeters, visit);
    REQUIRE(match != nullptr);
    return *match;
}

struct WallSample {
    double y, width, height, mm3_per_mm;
};

WallSample sample_top(const ExtrusionLoop &loop, coord_t x)
{
    WallSample sample{-std::numeric_limits<double>::infinity(), 0., 0., 0.};
    for (const ExtrusionPath &path : loop.paths) {
        if (path.role() != erPerimeter)
            continue;
        for (size_t i = 1; i < path.polyline.points.size(); ++i) {
            const Point3 &a = path.polyline.points[i - 1], &b = path.polyline.points[i];
            if (a.x() == b.x() || x < std::min(a.x(), b.x()) || x > std::max(a.x(), b.x()))
                continue;
            const double t = double(x - a.x()) / double(b.x() - a.x());
            const double y = unscale<double>(a.y() + t * double(b.y() - a.y()));
            if (y > sample.y)
                sample = {y, path.width, path.height, path.mm3_per_mm};
        }
    }
    REQUIRE(std::isfinite(sample.y));
    return sample;
}

void check_overlap_wall_owners(const DynamicPrintConfig &config, const char *key, const char *value, int layer_id, size_t owners)
{
    Print print;
    Model model;
    init_print({make_cube(20., 10., 1.2)}, print, model, config, nullptr, false);
    TriangleMesh right_half = make_cube(11., 12., 3.);
    right_half.translate(10.f, -1.f, -1.f);
    DynamicPrintConfig modifier;
    modifier.set_deserialize_strict(key, value);
    model.objects.front()->add_volume(std::move(right_half), ModelVolumeType::PARAMETER_MODIFIER, false)->config.apply(modifier);
    print.apply(model, config);
    REQUIRE(print.objects().size() == 1);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() == 6); // 1.2 mm at 0.2 mm per layer.
    Layer &layer = *object.get_layer(layer_id);
    REQUIRE(layer.regions().size() == 2);
    layer.make_perimeters();

    // A shared wall set belongs to just one of the two nonempty regions.
    size_t actual = 0;
    for (const LayerRegion *region : layer.regions()) {
        REQUIRE_FALSE(region->slices.empty());
        if (!region->perimeters.empty())
            ++actual;
    }
    CHECK(actual == owners);
}

} // namespace

TEST_CASE("Only active overhang overlap differences separate the walls of adjacent regions", "[Perimeters][OverhangOverlap][Regression]")
{
    const auto [generator, detect, limit, key, value, owners] =
        GENERATE(table<const char *, bool, const char *, const char *, const char *, size_t>({
            {"arachne", true,  "0%",  "overhang_wall_overlap",       "20%", 2},
            {"arachne", true,  "12%", "overhang_wall_overlap_start", "40%", 2},
            {"arachne", true,  "12%", "overhang_wall_overlap_full",  "60%", 2},
            {"arachne", true,  "0%",  "overhang_wall_overlap_start", "40%", 1},
            {"arachne", false, "12%", "overhang_wall_overlap",       "20%", 1},
            {"classic", true,  "12%", "overhang_wall_overlap",       "20%", 1},
            {"arachne", true,  "12%", "sparse_infill_density",      "15%", 1},
        }));
    CAPTURE(generator, detect, limit, key, value);
    DynamicPrintConfig config = overhang_overlap_config();
    config.set_deserialize_strict({{"wall_generator", generator}, {"detect_overhang_wall", detect}, {"overhang_wall_overlap", limit}});
    check_overlap_wall_owners(config, key, value, 2, owners);
}

TEST_CASE("Regions share walls when both full overlap thresholds are at or below activation", "[Perimeters][OverhangOverlap][Regression]")
{
    DynamicPrintConfig config = overhang_overlap_config();
    config.set_deserialize_strict({{"overhang_wall_overlap", "12%"}, {"overhang_wall_overlap_full", "10%"}});
    check_overlap_wall_owners(config, "overhang_wall_overlap_full", "25%", 2, 1);
}

TEST_CASE("Overlap overrides share walls when the threshold or wall count precludes widening", "[Perimeters][OverhangOverlap][Regression]")
{
    const auto [start, loops, alternate, density, top_layers, layer_id, owners] =
        GENERATE(table<const char *, int, bool, const char *, int, int, size_t>({
            {"100%", 3, false, "15%", 0, 2, 1},
            // Only odd layer IDs with infill get the alternating extra wall.
            {"25%",  1, false, "15%", 0, 3, 1},
            {"25%",  1, true,  "15%", 0, 2, 1},
            {"25%",  1, true,   "0%", 0, 3, 1},
            {"25%",  1, true,  "15%", 0, 3, 2},
            // The topmost layer is reduced to one wall only with a top shell.
            {"25%",  3, false, "15%", 1, 5, 1},
            {"25%",  3, false, "15%", 0, 5, 2},
            {"25%",  3, false, "15%", 1, 2, 2},
        }));
    CAPTURE(start, loops, alternate, density, top_layers, layer_id);
    DynamicPrintConfig config = overhang_overlap_config();
    config.set_deserialize_strict({{"overhang_wall_overlap_start", start}, {"wall_loops", loops},
                                   {"alternate_extra_wall", alternate}, {"sparse_infill_density", density},
                                   {"top_shell_layers", top_layers}, {"only_one_wall_top", true}});
    check_overlap_wall_owners(config, "overhang_wall_overlap", "20%", layer_id, owners);
}

TEST_CASE("Changing wall overlap or overhang detection invalidates walls and supports without reslicing", "[Perimeters][OverhangOverlap][Regression]")
{
    const auto [limit, thick, key, value] = GENERATE(table<const char *, bool, const char *, const char *>({
        {"12%", false, "overhang_wall_overlap",       "20%"},
        {"12%", false, "overhang_wall_overlap_start", "40%"},
        {"12%", false, "overhang_wall_overlap_full",  "60%"},
        {"12%", false, "detect_overhang_wall",        "0"},
        // Thick bridge clearance uses overhang detection even with overlap off.
        {"0%",  true,  "detect_overhang_wall",        "0"},
    }));
    CAPTURE(limit, thick, key, value);
    DynamicPrintConfig config = overhang_overlap_config(thick);
    config.set_deserialize_strict({{"overhang_wall_overlap", limit}, {"enable_support", true},
                                   {"support_type", "normal(auto)"}, {"bridge_no_support", !thick}, {"support_top_z_distance", 0.2}});
    Print print;
    Model model;
    init_print({make_cube(10., 10., 1.2)}, print, model, config);
    print.process();
    REQUIRE(print.objects().front()->is_step_done(posPerimeters));
    REQUIRE(print.objects().front()->is_step_done(posSupportMaterial));

    config.set_deserialize_strict(key, value);
    print.apply(model, config);
    CHECK(print.objects().front()->is_step_done(posSlice));
    CHECK_FALSE(print.objects().front()->is_step_done(posPerimeters));
    CHECK_FALSE(print.objects().front()->is_step_done(posSupportMaterial));
}

TEST_CASE("Enabling wall overlap regenerates the same bridge supports as a fresh slice", "[Perimeters][OverhangOverlap][Regression]")
{
    // Four 0.8 mm walls on each side fill the 6.1 mm deck. At the half-nozzle
    // cut the inner walls are still widening, so their unsupported spans no
    // longer qualify for the straight-bridge exemption.
    TriangleMesh bridge = Slic3r::Test::mesh(TestMesh::bridge);
    bridge.scale(Vec3f(1.f, 0.61f, 0.4f));
    DynamicPrintConfig config = overhang_overlap_config();
    config.set_deserialize_strict({
        {"wall_loops", 4}, {"outer_wall_line_width", 0.8}, {"inner_wall_line_width", 0.8},
        {"bridge_line_width", 0.}, {"overhang_wall_overlap_full", "100%"},
        {"enable_support", true}, {"support_type", "normal(auto)"}, {"support_style", "snug"},
        {"bridge_no_support", true}, {"support_remove_small_overhang", false},
        {"support_threshold_angle", 45}, {"support_expansion", 0.}, {"support_top_z_distance", 0.2},
        {"support_interface_top_layers", 2}, {"support_interface_spacing", 0.},
    });
    Print print;
    Model model;
    init_print({bridge}, print, model, config);
    print.process();

    config.set_deserialize_strict("overhang_wall_overlap", "20%");
    Print fresh;
    init_and_process_print({bridge}, fresh, config);
    const PrintObject &expected = *fresh.objects().front();
    REQUIRE(expected.support_layer_count() > 0);
    const auto footprint = [](const SupportLayer *layer) {
        return layer ? union_ex(layer->support_fills.polygons_covered_by_width()) : ExPolygons{};
    };
    // Require a real change at the contact layer before comparing the two 20% slices.
    const SupportLayer *contact = expected.support_layers().back();
    const SupportLayer *before = print.objects().front()->get_support_layer_at_printz(contact->print_z, EPSILON);
    const double mm2 = SCALING_FACTOR * SCALING_FACTOR;
    REQUIRE(area(diff_ex(footprint(contact), footprint(before))) * mm2 > 1.);

    print.apply(model, config);
    REQUIRE(print.objects().front()->is_step_done(posSlice));
    print.process();
    const PrintObject &actual = *print.objects().front();
    REQUIRE(actual.support_layer_count() == expected.support_layer_count());
    for (const SupportLayer *layer : expected.support_layers()) {
        CAPTURE(layer->print_z);
        const SupportLayer *resliced = actual.get_support_layer_at_printz(layer->print_z, EPSILON);
        REQUIRE(resliced != nullptr);
        CHECK_THAT(area(xor_ex(footprint(layer), footprint(resliced))) * mm2, Catch::Matchers::WithinAbs(0., 0.001));
    }
}

TEST_CASE("Overhang overlap preserves the joined interior of a narrow rib", "[Perimeters][OverhangOverlap][Regression]")
{
    const int overlap_percent = GENERATE(12, 20);
    CAPTURE(overlap_percent);
    constexpr double rib_length = 20., rib_width = 2., rib_height = 6.;
    // Lean 60 degrees from vertical without changing the 2mm horizontal section.
    const TriangleMesh rib = sheared_block(make_cube(rib_length, rib_width, rib_height), 0., std::sqrt(3.));
    DynamicPrintConfig config = overhang_overlap_config();
    Print original, adjusted;
    init_and_process_print({rib}, original, config);
    config.set_deserialize_strict("overhang_wall_overlap", std::to_string(overlap_percent) + "%");
    init_and_process_print({rib}, adjusted, config);
    const auto &original_layers = original.objects().front()->layers();
    const auto &adjusted_layers = adjusted.objects().front()->layers();
    REQUIRE(original_layers.size() == size_t(std::lround(rib_height / config.opt_float("layer_height"))));
    REQUIRE(adjusted_layers.size() == original_layers.size());

    // Keep the middle 10mm of the rib, away from corners and exterior edges.
    const Point half_size(scaled<coord_t>(rib_length / 4.), scaled<coord_t>(rib_width / 4.));
    const double area_scale = SCALING_FACTOR * SCALING_FACTOR;
    const auto wall_coverage = [](const Layer &layer) {
        Polygons coverage;
        for (const LayerRegion *region : layer.regions())
            region->perimeters.polygons_covered_by_width(coverage, 0.f);
        return union_ex(coverage);
    };
    for (size_t layer_idx = 1; layer_idx + 1 < original_layers.size(); ++layer_idx) {
        CAPTURE(layer_idx);
        const Layer &before_layer = *original_layers[layer_idx], &after_layer = *adjusted_layers[layer_idx];
        const Point center = get_extents(before_layer.lslices).center();
        // The +Y side leans far enough to reach the full overlap threshold.
        // Check the increase as well as coverage so a no-op cannot pass.
        const WallSample before = sample_top(first_inner_loop(before_layer), center.x());
        const WallSample after  = sample_top(first_inner_loop(after_layer), center.x());
        const LayerRegion &region = *before_layer.regions().front();
        const double spacing = std::min(region.flow(frExternalPerimeter).spacing(), region.flow(frPerimeter).spacing());
        const double extra = spacing * overlap_percent / 100.;
        CHECK_THAT(after.width - before.width, Catch::Matchers::WithinAbs(extra, 0.001));
        CHECK_THAT(after.y - before.y, Catch::Matchers::WithinAbs(extra / 2., 0.001));

        const Polygons interior{BoundingBox(center - half_size, center + half_size).polygon()};
        const ExPolygons covered_before = intersection_ex(wall_coverage(before_layer), interior);
        // The unadjusted walls fill this central band; no infill can mask a new gap.
        REQUIRE(area(covered_before) * area_scale > 0.99 * (rib_length / 2.) * (rib_width / 2.));
        const double lost_area = area(diff_ex(covered_before, wall_coverage(after_layer))) * area_scale;
        CHECK_THAT(lost_area, Catch::Matchers::WithinAbs(0., 0.005));
    }
}

TEST_CASE("Overhang overlap widens ordinary wall segments without moving adjoining thick bridges", "[Perimeters][OverhangOverlap][Regression]")
{
    constexpr double height = 1.2, bridge_diameter = 0.4;
    // The first inner loop bridges on its right side (0.9mm offset per layer),
    // while its top side remains ordinary but has an unsupported outer neighbor.
    const TriangleMesh block = sheared_block(make_cube(20., 6., height), 4.5, std::sqrt(3.));
    DynamicPrintConfig config = overhang_overlap_config(/*thick_bridges=*/true);
    config.set_deserialize_strict({{"bridge_line_width", bridge_diameter}, {"sparse_infill_density", "15%"}});
    Print original, adjusted;
    init_and_process_print({block}, original, config);
    config.set_deserialize_strict("overhang_wall_overlap", "20%");
    init_and_process_print({block}, adjusted, config);
    const auto &original_layers = original.objects().front()->layers();
    const auto &adjusted_layers = adjusted.objects().front()->layers();
    REQUIRE(original_layers.size() == size_t(std::lround(height / config.opt_float("layer_height"))));
    REQUIRE(adjusted_layers.size() == original_layers.size());
    const size_t middle = original_layers.size() / 2;

    ExPolygons original_fill, adjusted_fill;
    for (const LayerRegion *region : original_layers[middle]->regions())
        append(original_fill, region->fill_no_overlap_expolygons);
    for (const LayerRegion *region : adjusted_layers[middle]->regions())
        append(adjusted_fill, region->fill_no_overlap_expolygons);
    REQUIRE_FALSE(original_fill.empty());
    REQUIRE_FALSE(adjusted_fill.empty());
    CHECK(xor_ex(original_fill, adjusted_fill).empty());

    const ExtrusionLoop &before = first_inner_loop(*original_layers[middle]);
    const ExtrusionLoop &after = first_inner_loop(*adjusted_layers[middle]);
    const auto bridges = [](const ExtrusionLoop &loop) {
        // Ignore traversal direction, but retain duplicate segments and their extrusion settings.
        std::multimap<std::pair<Point, Point>, const ExtrusionPath *> segments;
        Points joins;
        for (size_t i = 0; i < loop.paths.size(); ++i) {
            const ExtrusionPath &path = loop.paths[i], &next = loop.paths[(i + 1) % loop.paths.size()];
            REQUIRE(path.last_point() == next.first_point());
            if ((path.role() == erOverhangPerimeter) != (next.role() == erOverhangPerimeter))
                joins.push_back(path.last_point());
            if (path.role() == erOverhangPerimeter)
                for (const Line &line : path.as_polyline().lines())
                    segments.emplace(std::minmax(line.a, line.b), &path);
        }
        std::sort(joins.begin(), joins.end());
        return std::make_pair(std::move(segments), std::move(joins));
    };
    const auto [original_bridges, original_joins] = bridges(before);
    const auto [adjusted_bridges, adjusted_joins] = bridges(after);
    REQUIRE_FALSE(original_bridges.empty());
    REQUIRE(adjusted_bridges.size() == original_bridges.size());
    auto actual = adjusted_bridges.begin();
    for (const auto &[segment, path] : original_bridges) {
        CAPTURE(segment);
        // Thin bridges have the same role but keep the ordinary layer height.
        REQUIRE_THAT(path->height, Catch::Matchers::WithinAbs(bridge_diameter, 1e-6));
        CHECK(actual->first == segment);
        CHECK_THAT(actual->second->width, Catch::Matchers::WithinAbs(path->width, 1e-12));
        CHECK_THAT(actual->second->height, Catch::Matchers::WithinAbs(path->height, 1e-12));
        CHECK_THAT(actual->second->mm3_per_mm, Catch::Matchers::WithinAbs(path->mm3_per_mm, 1e-12));
        ++actual;
    }

    // This is one mixed inner wall, with one bridge portion and two fixed joins.
    REQUIRE(original_joins.size() == 2);
    CHECK(adjusted_joins == original_joins);
    const Point top_join = original_joins[0].y() >= original_joins[1].y() ? original_joins[0] : original_joins[1];

    // The transition spans at most five nozzle diameters (2mm here).
    // Sample on the straight ordinary side, near its fixed bridge join and beyond the transition.
    const coord_t near_x = top_join.x() - scaled<coord_t>(0.3);
    const coord_t far_x = top_join.x() - scaled<coord_t>(2.5);
    const WallSample near_before = sample_top(before, near_x), near_after = sample_top(after, near_x);
    const WallSample far_before = sample_top(before, far_x), far_after = sample_top(after, far_x);
    REQUIRE_THAT(near_before.y, Catch::Matchers::WithinAbs(unscale<double>(top_join.y()), 1e-6));
    REQUIRE_THAT(far_before.y, Catch::Matchers::WithinAbs(near_before.y, 1e-6));
    const double near_shift = near_after.y - near_before.y;
    const double far_shift = far_after.y - far_before.y;
    CHECK(far_shift > 0.01);
    CHECK(near_shift >= -EPSILON);
    CHECK(near_shift < far_shift - 0.005);
    CHECK(far_after.width > far_before.width + 0.01);
    CHECK(near_after.width < far_after.width - 0.005);
    CHECK_THAT(far_after.height, Catch::Matchers::WithinAbs(far_before.height, 1e-12));
    CHECK(far_after.mm3_per_mm > far_before.mm3_per_mm);
}

TEST_CASE("Thin bridge cuts interpolate the widened inner wall at the cut position", "[Perimeters][OverhangOverlap][Regression]")
{
    DynamicPrintConfig config = overhang_overlap_config();
    const double layer_height = config.opt_float("layer_height");
    // A 4mm step puts both cuts on straight walls. Their spacing exceeds the
    // nozzle diameter, so overlap is still rising at the half-nozzle cut.
    const TriangleMesh block = sheared_block(make_cube(20., 8., 1.2), 4. / layer_height, 0.);
    config.set_deserialize_strict({
        {"outer_wall_line_width", 0.6}, {"inner_wall_line_width", 0.6},
        {"overhang_wall_overlap", "20%"}, {"overhang_wall_overlap_start", "0%"}, {"overhang_wall_overlap_full", "100%"},
    });
    Print print;
    Model model;
    init_print({block}, print, model, config);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() > 2);
    Layer &layer = *object.get_layer(2);
    layer.make_perimeters();

    const ExtrusionLoop &loop = first_inner_loop(layer);
    const Point center = get_extents(layer.lslices).center();
    const WallSample reference = sample_top(loop, center.x());
    const double half_span = reference.y - unscale<double>(center.y());
    size_t cuts = 0;
    for (size_t i = 0; i < loop.paths.size(); ++i) {
        const ExtrusionPath &a = loop.paths[i], &b = loop.paths[(i + 1) % loop.paths.size()];
        if (a.role() == b.role())
            continue;
        REQUIRE(a.last_point() == b.first_point());
        const ExtrusionPath &ordinary = a.role() == erPerimeter ? a : b;
        const ExtrusionPath &bridge = a.role() == erOverhangPerimeter ? a : b;
        REQUIRE_THAT(bridge.height, Catch::Matchers::WithinAbs(layer_height, 1e-6));
        // Width increases toward the bridge, so the ordinary segment's wider
        // endpoint is the cut itself. Its inner edge must stay in place.
        const double shift = unscale<double>(std::abs(a.last_point().y() - center.y())) - half_span;
        REQUIRE(shift > 0.01);
        CHECK_THAT(ordinary.width - reference.width, Catch::Matchers::WithinAbs(2. * shift, 0.001));
        ++cuts;
    }
    CHECK(cuts == 2);
}

TEST_CASE("Extra perimeters on an adjacent region keep a single-wall overlap setting from widening it", "[Perimeters][OverhangOverlap][Regression]")
{
    const TriangleMesh block = sheared_block(make_cube(20., 6., 1.2), 0., std::sqrt(3.));
    DynamicPrintConfig config = overhang_overlap_config();
    config.set_deserialize_strict({{"wall_loops", 1}, {"overhang_wall_overlap", "20%"}});

    auto build_and_slice = [&](bool extra_perimeter, Print &print, Model &model) {
        init_print({block}, print, model, config, nullptr, false);
        TriangleMesh right_half = make_cube(11., 20., 3.);
        right_half.translate(10.f, -2.f, -1.f);
        DynamicPrintConfig modifier;
        // Two explicit walls keep the reference region separate even without the overlap check.
        modifier.set_deserialize_strict({{"overhang_wall_overlap", "0%"}, {"wall_loops", extra_perimeter ? 1 : 2}});
        model.objects.front()->add_volume(std::move(right_half), ModelVolumeType::PARAMETER_MODIFIER, false)->config.apply(modifier);
        print.apply(model, config);
        PrintObject &object = *print.get_object(0);
        object.slice();
        REQUIRE(object.layers().size() > 2);
        Layer &layer = *object.get_layer(2);
        REQUIRE(layer.regions().size() == 2);
        for (LayerRegion *region : layer.regions()) {
            REQUIRE_FALSE(region->slices.empty());
            if (extra_perimeter && region->region().config().overhang_wall_overlap.value == 0.)
                for (Surface &surface : region->slices.surfaces)
                    surface.extra_perimeters = 1;
        }
        layer.make_perimeters();
        return &layer;
    };

    Print baseline_print, test_print;
    Model baseline_model, test_model;
    const Layer &baseline = *build_and_slice(false, baseline_print, baseline_model);
    const Layer &adjusted = *build_and_slice(true, test_print, test_model);

    size_t owners = 0;
    for (const LayerRegion *region : adjusted.regions())
        if (!region->perimeters.empty())
            ++owners;
    CHECK(owners == 2);

    const BoundingBox bounds = get_extents(baseline.lslices);
    const coord_t right_x = (bounds.center().x() + bounds.max.x()) / 2;
    const WallSample before = sample_top(first_inner_loop(baseline), right_x);
    const WallSample after = sample_top(first_inner_loop(adjusted), right_x);
    CHECK_THAT(after.width, Catch::Matchers::WithinAbs(before.width, 1e-6));
    CHECK_THAT(after.y, Catch::Matchers::WithinAbs(before.y, 1e-6));
}

TEST_CASE("Each island gets one outer wall when a region matches two overlap groups", "[Perimeters][OverhangOverlap][Regression]")
{
    DynamicPrintConfig config = overhang_overlap_config();
    config.set_deserialize_strict({{"wall_loops", 1}, {"alternate_extra_wall", true}, {"sparse_infill_density", "15%"}});
    Print print;
    Model model;
    init_print({make_cube(10., 10., 1.2)}, print, model, config, nullptr, false);
    // On odd layers only A has an extra wall. A skips B (20%) and accepts C (0%).
    // B and C are both single-wall regions, but B must not take C a second time.
    for (const auto &[x, overlap] : {std::pair{15.f, "20%"}, std::pair{30.f, "0%"}}) {
        TriangleMesh part = make_cube(10., 10., 1.2);
        part.translate(x, 0.f, 0.f);
        DynamicPrintConfig overrides;
        overrides.set_deserialize_strict({{"sparse_infill_density", "0%"}, {"overhang_wall_overlap", overlap}});
        model.objects.front()->add_volume(std::move(part))->config.apply(overrides);
    }
    print.apply(model, config);
    PrintObject &object = *print.get_object(0);
    object.slice();
    REQUIRE(object.layers().size() > 3);
    Layer &layer = *object.get_layer(3);
    REQUIRE(layer.regions().size() == 3);
    REQUIRE(layer.lslices.size() == 3);
    REQUIRE(layer.regions()[0]->region().config().sparse_infill_density.value > 0.);
    REQUIRE(layer.regions()[1]->region().config().overhang_wall_overlap.value > 0.);
    layer.make_perimeters();

    size_t owners = 0;
    Points outer_starts;
    for (const LayerRegion *region : layer.regions()) {
        if (region->perimeters.empty())
            continue;
        ++owners;
        const ExtrusionEntityCollection walls = region->perimeters.flatten();
        for (const ExtrusionEntity *entity : walls.entities)
            if (const auto *loop = dynamic_cast<const ExtrusionLoop *>(entity); loop && is_outer_wall(*loop))
                outer_starts.push_back(loop->first_point());
    }
    CHECK(owners == 2);
    for (const ExPolygon &island : layer.lslices)
        CHECK(std::count_if(outer_starts.begin(), outer_starts.end(), [&](const Point &p) { return island.contains(p); }) == 1);
}

TEST_CASE("Fuzzy skin disables overhang wall overlap in the affected region", "[Perimeters][OverhangOverlap][Regression]")
{
    const TriangleMesh block = sheared_block(make_cube(20., 6., 1.2), 0., std::sqrt(3.));
    DynamicPrintConfig base = overhang_overlap_config();

    SECTION("Active fuzzy skin modes prevent inner wall widening")
    {
        const char *mode = GENERATE("external", "hole", "all", "allwalls");
        CAPTURE(mode);
        DynamicPrintConfig cfg0 = base;
        cfg0.set_deserialize_strict({{"fuzzy_skin", mode}, {"overhang_wall_overlap", "0%"}});
        DynamicPrintConfig cfg20 = base;
        cfg20.set_deserialize_strict({{"fuzzy_skin", mode}, {"overhang_wall_overlap", "20%"}});

        Print p0, p20;
        init_and_process_print({block}, p0, cfg0);
        init_and_process_print({block}, p20, cfg20);
        const Layer &l0 = *p0.objects().front()->get_layer(2);
        const Layer &l20 = *p20.objects().front()->get_layer(2);
        const ExtrusionLoop &loop0 = first_inner_loop(l0);
        const ExtrusionLoop &loop20 = first_inner_loop(l20);

        if (std::string(mode) == "allwalls") {
            float max_width_0 = 0.f, max_width_20 = 0.f;
            for (const ExtrusionPath &path : loop0.paths)
                max_width_0 = std::max(max_width_0, path.width);
            for (const ExtrusionPath &path : loop20.paths)
                max_width_20 = std::max(max_width_20, path.width);
            CHECK_THAT(max_width_20, Catch::Matchers::WithinAbs(max_width_0, 0.001));
        } else {
            const coord_t center_x = get_extents(l0.lslices).center().x();
            const WallSample before = sample_top(loop0, center_x);
            const WallSample after = sample_top(loop20, center_x);
            CHECK_THAT(after.width, Catch::Matchers::WithinAbs(before.width, 1e-6));
            CHECK_THAT(after.y, Catch::Matchers::WithinAbs(before.y, 1e-6));
        }
    }

    SECTION("Painted-only fuzzy skin keeps overlap active when unpainted")
    {
        DynamicPrintConfig cfg0 = base;
        cfg0.set_deserialize_strict({{"fuzzy_skin", "none"}, {"overhang_wall_overlap", "0%"}});
        DynamicPrintConfig cfg20 = base;
        cfg20.set_deserialize_strict({{"fuzzy_skin", "none"}, {"overhang_wall_overlap", "20%"}});

        Print p0, p20;
        init_and_process_print({block}, p0, cfg0);
        init_and_process_print({block}, p20, cfg20);
        const Layer &l0 = *p0.objects().front()->get_layer(2);
        const Layer &l20 = *p20.objects().front()->get_layer(2);
        const coord_t center_x = get_extents(l0.lslices).center().x();
        const WallSample before = sample_top(first_inner_loop(l0), center_x);
        const WallSample after = sample_top(first_inner_loop(l20), center_x);
        const LayerRegion &region = *l0.regions().front();
        const double extra = 0.2 * std::min(region.flow(frExternalPerimeter).spacing(), region.flow(frPerimeter).spacing());
        CHECK_THAT(after.width - before.width, Catch::Matchers::WithinAbs(extra, 0.001));
    }

    SECTION("Fuzzy skin regions share walls when overlap is inactive and split from non-fuzzy active regions")
    {
        const auto [base_fuzzy, base_overlap, mod_key, mod_val, owners] =
            GENERATE(table<const char *, const char *, const char *, const char *, size_t>({
                {"all",            "0%",  "overhang_wall_overlap", "20%", 1},
                {"allwalls",       "0%",  "overhang_wall_overlap", "20%", 1},
                {"disabled_fuzzy", "20%", "fuzzy_skin",            "all", 2},
                {"none",           "20%", "overhang_wall_overlap", "0%",  2},
            }));
        CAPTURE(base_fuzzy, base_overlap, mod_key, mod_val);
        DynamicPrintConfig cfg = base;
        cfg.set_deserialize_strict({{"fuzzy_skin", base_fuzzy}, {"overhang_wall_overlap", base_overlap}});
        check_overlap_wall_owners(cfg, mod_key, mod_val, 2, owners);
    }
}

TEST_CASE("Thin bridge overhang classification uses the unadjusted centerline", "[Perimeters][OverhangOverlap][Regression]")
{
    DynamicPrintConfig config = overhang_overlap_config(/*thick_bridges=*/false);
    const double layer_height = config.opt_float("layer_height");
    // Shift 0.765 mm per layer in +Y: the native first inner wall sits ~0.18 mm
    // past the lower slice (inside the 0.20 mm half-nozzle bridge cutoff), while
    // 20% overlap pushes the widened centerline past 0.20 mm.
    const TriangleMesh block = sheared_block(make_cube(20., 6., 1.2), 0., 0.765 / layer_height);
    Print original, adjusted;
    init_and_process_print({block}, original, config);
    config.set_deserialize_strict("overhang_wall_overlap", "20%");
    init_and_process_print({block}, adjusted, config);

    const Layer &before_layer = *original.objects().front()->get_layer(2);
    const Layer &after_layer  = *adjusted.objects().front()->get_layer(2);
    const ExtrusionLoop &before = first_inner_loop(before_layer);
    const ExtrusionLoop &after  = first_inner_loop(after_layer);
    const auto has_overhang_role = [](const ExtrusionLoop &loop) {
        return std::any_of(loop.paths.begin(), loop.paths.end(),
                           [](const ExtrusionPath &p) { return p.role() == erOverhangPerimeter; });
    };
    REQUIRE_FALSE(has_overhang_role(before));
    CHECK_FALSE(has_overhang_role(after));

    const coord_t center_x = get_extents(before_layer.lslices).center().x();
    const WallSample s0 = sample_top(before, center_x);
    const WallSample s1 = sample_top(after, center_x);
    const LayerRegion &region = *before_layer.regions().front();
    const double extra = 0.2 * std::min(region.flow(frExternalPerimeter).spacing(), region.flow(frPerimeter).spacing());
    CHECK_THAT(s1.width - s0.width, Catch::Matchers::WithinAbs(extra, 0.001));
}

TEST_CASE("Low activation threshold applies overlap on shallow overhangs with precise outer wall", "[Perimeters][OverhangOverlap][Regression]")
{
    DynamicPrintConfig config = overhang_overlap_config();
    const double layer_height = config.opt_float("layer_height");
    // The 0.035 mm shift is less than the precise-wall inset (~0.043 mm).
    // The unsupported fraction is 0.5 - (0.21 - 0.035) / 0.377, about 3.6%.
    const TriangleMesh block = sheared_block(make_cube(20., 6., 1.2), 0., 0.035 / layer_height);
    config.set_deserialize_strict({
        {"precise_outer_wall", true},
        {"resolution", 0.005}, // Below 2% of the 0.34 mm minimum bead, so the island check runs.
        {"overhang_wall_overlap_start", "2%"},
        {"overhang_wall_overlap_full", "15%"},
    });
    Print original, adjusted;
    init_and_process_print({block}, original, config);
    config.set_deserialize_strict("overhang_wall_overlap", "20%");
    init_and_process_print({block}, adjusted, config);

    const Layer &before_layer = *original.objects().front()->get_layer(2);
    const Layer &after_layer  = *adjusted.objects().front()->get_layer(2);
    const coord_t center_x = get_extents(before_layer.lslices).center().x();
    const WallSample before = sample_top(first_inner_loop(before_layer), center_x);
    const WallSample after  = sample_top(first_inner_loop(after_layer), center_x);
    CHECK(after.width > before.width + 0.005);
}
